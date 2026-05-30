#include <iostream>
#include <cstdio>
#include <unistd.h>
#include <netdb.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <sys/epoll.h>
#include <fcntl.h>
#include <errno.h>
#include <cstring>
#include <string>
#include <algorithm>
#include <fstream>
#include <map>
#include <vector>
#include <csignal>
#include "http_conn.h"
#include "threadpool.h"
#include "lst_timer.h"
#include "log.h"

using namespace std;

const int MAX_FD = 65536; //Linux默认最大文件描述符数量
std::vector<http_conn> users(MAX_FD); //为每一个可能的fd准备一个管家对象（堆分配）
std::vector<client_data> user_timer(MAX_FD);


static int pipefd[2];//信号通知管道
static sort_timer_lst timer_lst;
static int epollfd = 0;

//信号处理函数：只负责把信号发给管道，不跑复杂逻辑
void sig_handler(int sig)
{
	int save_errno = errno;
	int msg = sig;
	send(pipefd[1],(char*)&msg,1,0);
	errno = save_errno;
}
//设置信号监听
void addsig(int sig, void(handler)(int),bool restart = true)
{
	struct sigaction sa;
	memset(&sa,'\0',sizeof(sa));
	sa.sa_handler = handler;	//设置信号处理函数
	if(restart)sa.sa_flags |= SA_RESTART;
	sigfillset(&sa.sa_mask);	//阻塞所有其他信号
	sigaction(sig,&sa,NULL);
}
//定时器回调函数：当一个连接超时，需要在epoll中删除它并关闭socket
void cb_func(client_data *user_data)
{
	epoll_ctl(epollfd,EPOLL_CTL_DEL,user_data->sockfd,0);
	close(user_data->sockfd);
	LOG_INFO("定时器触发：关闭连接 fd:%d",user_data->sockfd);
}


int setnonblocking(int fd)
{
	int flags = fcntl(fd, F_GETFL,0);
	if(flags == -1)
	{
		return -1;
	}
	flags |= O_NONBLOCK;
	if(fcntl(fd,F_SETFL,flags) == -1)
	{
		return -1;
	}
	return 0;
}

//将文件描述符注册到epoll树上
void addfd(int epollfd, int fd, bool one_shot)
{
	epoll_event event;
	event.data.fd = fd;
	//EPOLLIN:读事件   |   EPOLLET:边缘触发模式   |   EPOLLRDHUP:对端断开连接
	event.events = EPOLLIN | EPOLLET | EPOLLRDHUP;
	if(one_shot)
	{
		event.events |= EPOLLONESHOT;
	}
	epoll_ctl(epollfd,EPOLL_CTL_ADD,fd,&event);
	setnonblocking(fd);	//必须设置为非阻塞
}

//配置读取函数
map<string,string> readConfig(const string &filename)
{
	map<string,string> config;
	ifstream file(filename);
	string line;
	
	if(!file.is_open())
	{
		LOG_INFO("无法打开配置文件：%s 将使用默认配置",filename.c_str());
		return config;
	}
	
	while(getline(file,line))
	{
		size_t delimiterPos = line.find("=");
		if(delimiterPos != string::npos)
		{
			string key = line.substr(0,delimiterPos);
			string value = line.substr(delimiterPos + 1);
			config[key] = value;
		}
	}
	return config;
}

int main(int argc, char *argv[])
{	
	addsig(SIGPIPE,SIG_IGN);
	Log::get_instance()->init("ServerLog",8192,2000000,10000);

	//判断命令行输入
	if(argc != 2)
	{
		cerr << "Usage: " << argv[0] << " port_number" << endl;
		LOG_ERROR("Usage: %s port_number",argv[0]);
		return -1;
	}
	
	//1.创建套接字监听
	int listenfd = socket(AF_INET,SOCK_STREAM,0);
	if(listenfd == -1)
	{
		LOG_ERROR("listenfd socket failed");
		return -1;
	}
	//设置非阻塞
	if(setnonblocking(listenfd) == -1)
	{
		LOG_ERROR("listenfd setnonblocking error");
		close(listenfd);
		return -1;
	}
	//2.设置端口复用，方便快速重启
	int opt = 1;
	setsockopt(listenfd,SOL_SOCKET,SO_REUSEADDR,&opt,sizeof(opt));
	//3.绑定地址和端口
	struct sockaddr_in servaddr;
	memset(&servaddr,0,sizeof(servaddr));
	
	servaddr.sin_family = AF_INET;
	servaddr.sin_addr.s_addr = htonl(INADDR_ANY);
	servaddr.sin_port = htons(atoi(argv[1]));
	
	if(bind(listenfd,(struct sockaddr*)&servaddr,sizeof(servaddr)) != 0)
	{
		LOG_ERROR("bind failed");
		close(listenfd);
		return -1;
	}
	//4.开始监听
	/*if(listen(listenfd,5) != 0)*/
	if(listen(listenfd,SOMAXCONN) != 0)
	{
		LOG_ERROR("listen failed");
		close(listenfd);
		return -1;
	}
	//5.创建epoll实例
	epollfd = epoll_create1(0); //epoll_create1(0)替代过时的epoll_create
	http_conn::m_epollfd = epollfd;   // 设置静态成员
	if(epollfd == -1)
	{
		LOG_ERROR("epoll create failed");
		close(listenfd);
		return -1;
	}
	//6.将监听套接字加入epoll,监听可读事件
	struct epoll_event ev;			//用来设置要监控的事件，然后通过epoll_ctl添加到epoll实例中
	ev.events = EPOLLIN | EPOLLET;
	//将listenfd注册到epoll监听的事件队列中，并设置它的触发条件为可读(EPOLLIN)和边缘触发(EPOLLET)
	ev.data.fd = listenfd;
	//调用epoll控制函数，将listenfd添加到epoll实例中，并关联事件ev
	if(epoll_ctl(epollfd,EPOLL_CTL_ADD,listenfd,&ev) != 0)	//监听listenfd上的可读事件，并使用边缘触发模式
	{
		LOG_ERROR("epoll ctl failed");
		close(listenfd);
		close(epollfd);
		return -1;
	}
	
	const int MAX_EVENTS = 64;
	
	struct epoll_event events[MAX_EVENTS];
	LOG_INFO("Server started on port %s,waiting for connections...",argv[1]);
	
	//读取配置文件
	auto config = readConfig("config.txt");
	
	//获取配置项
	string db_url = config.count("url") ? config["url"] : "localhost";
	string db_user = config.count("user") ? config["user"] : "root";
	string db_pass = config.count("pass") ? config["pass"] : "Zxc12345!";
	string db_name = config.count("databasename") ? config["databasename"] : "webdb";
	int db_port = config.count("port") ? stoi(config["port"]) : 3306;
	int max_conn = config.count("max_conn") ? stoi(config["max_conn"]) : 8;
	int thread_num = config.count("thread_num") ? stoi(config["thread_num"]) : 4;

	//数据库连接池实例化
	//获取单例并初始化
	connection_pool *connPool = connection_pool::GetInstance();
	connPool->init(db_url, db_user, db_pass, db_name, db_port, max_conn);
	//给http_conn类一个连接池指针
	http_conn::m_connPool = connPool;
	
	
	ThreadPool pool(thread_num);//创建线程池实例（线程数从配置文件读取）
	
	
	//创建管道：用于信号处理函数和主循环通信
	if(socketpair(PF_UNIX,SOCK_STREAM,0,pipefd) == -1)exit(-1);
	setnonblocking(pipefd[1]);
	//管道读端注册到epoll
	addfd(epollfd,pipefd[0],false);
	
	//注册信号：闹钟信号和终止信号
	addsig(SIGALRM,sig_handler,false);
	addsig(SIGTERM,sig_handler,false);
	//忽略SIGPIPE信号，防止被浏览器误杀
	addsig(SIGPIPE,SIG_IGN,false);
	
	bool stop_server = false;
	bool timeout = false;
	const int TIMESLOT = 5;//5秒检查一次过期的连接
	alarm(TIMESLOT);//开启闹钟
	
	
	//7.事件循环
	//服务器永不退出
	while(!stop_server)
	{
		//阻塞等待事件，返回有多少个fd就绪
		int nfds = epoll_wait(epollfd,events,MAX_EVENTS,-1);//(1)同步事件分离
		
		if(nfds == -1)
		{
			//如果errno是EINTR，说明是被信号（比如闹钟）中断的，这是正常现象，继续循环
			if(errno == EINTR)
			{
				continue;
			}
			LOG_INFO(" epoll wait failed, errno : %d",errno);
			break;
		}
		//遍历所有事件
		for(int i = 0; i < nfds; i++)
		{
			//当前触发事件的fd
			int fd = events[i].data.fd;
			//(2)处理新连接(Acceptor)
			//处理新连接
			if(fd == listenfd)	
			{
				//创建客户端socket
				struct sockaddr_in clientaddr;
				socklen_t clientlen = sizeof(clientaddr);
				while(true){
					int connfd = accept(listenfd,(struct sockaddr*)&clientaddr,&clientlen);
					if(connfd == -1)
					{
						if(errno == EAGAIN || errno == EWOULDBLOCK)	//errno只有在系统调用失败时才有意义
						{
							break;
						}
						else
						{
							
							LOG_ERROR("accept error: %s",strerror(errno));
							break;
						}
					}
					if(setnonblocking(connfd) == -1)
					{
						LOG_ERROR("connfd setnonblocking error");
						close(connfd);
						break;
					
					}
					
				
					ev.events = EPOLLIN | EPOLLET | EPOLLONESHOT;
					ev.data.fd = connfd;
					if(epoll_ctl(epollfd,EPOLL_CTL_ADD,connfd,&ev) == -1)
					{
						LOG_ERROR("epoll_ctl add connfd error");
						close(connfd);
					}
					else
					{
						users[connfd].init(connfd);
						//挂载定时器
						user_timer[connfd].address = clientaddr;
						user_timer[connfd].sockfd = connfd;
						
						util_timer *timer = new util_timer;
						timer->user_data = &user_timer[connfd];
						timer->cb_func = cb_func;//绑定定义的cd_func
						
						time_t cur = time(NULL);
						timer->expire = cur + 3 * TIMESLOT;//设置15秒超时
						user_timer[connfd].timer = timer;
						timer_lst.add_timer(timer);
						
						LOG_INFO("New client connected,fd = %d",connfd);
					}
				}
			}
			else if(fd == pipefd[0] && (events[i].events & EPOLLIN))
			{
				//处理信号事件
				char signals[1024];
				int ret = recv(pipefd[0],signals,sizeof(signals),0);
				if(ret <= 0)continue;
				for(int j = 0; j < ret; ++j)
				{
					switch(signals[j])
					{
						case SIGALRM:
							timeout  = true;//闹钟响了，标记一下
							break;
						case SIGTERM:
							stop_server = true;
							break;
					}
				}
			}
			else
			{
					
				if(events[i].events & (EPOLLERR | EPOLLHUP))
				{
					timer_lst.del_timer(user_timer[fd].timer);
					LOG_ERROR("EPOLLERR or EPOLLHUP on fd %d , closing",fd);
					users[fd].close_conn(epollfd);
					continue;
				}
				if(events[i].events & EPOLLIN)
				{
					//(3)分发给具体 Handler 的读方法
					//1.让管家去读网卡里面的数据
					if(users[fd].read())
					{
						
						//重置定时器
						util_timer *timer = user_timer[fd].timer;
						if(timer)
						{
							time_t cur = time(NULL);
							timer->expire = cur + 3 * TIMESLOT;
							timer_lst.adjust_timer(timer);//调整位置
							LOG_INFO("adjust timer once for fd: %d",fd);
						}
						
						
						//丢入线程池处理
						pool.enqueue([fd]()
						{
							HTTP_CODE ret = users[fd].process();	//解析
							
							if(ret == NO_REQUEST)
							{
								//请求还不完整，重新注册可读时间，让epoll继续监听
								users[fd].modfd(epollfd, fd, EPOLLIN);
								return;
							}
							
							//请求完整，准备发货
							if(users[fd].process_write(ret))
							{
								//准备完毕，直接让当前工作线程去通知epoll改为可写
								users[fd].modfd(epollfd, fd, EPOLLOUT);
							}
							else
							{
								//内部错误，直接断开连接清理资源
								users[fd].close_conn(epollfd);
							}
						});

					}
					else
					{
						//读失败(对方断开连接等)，主线程直接清理
						
						//清理定时器
						util_timer *timer = user_timer[fd].timer;
						if(timer)
						{
							timer_lst.del_timer(timer);
						}
						
						users[fd].close_conn(epollfd);
					}
				}
				else if(events[i].events & EPOLLOUT)
				{
					//(4)分发给具体 Handler 的写方法
					//epoll告诉我们：现在网卡空闲了，可以发货了
					if(!users[fd].write())
					{
						users[fd].close_conn(epollfd);
					}
				}
			}
			
			
		}
		
		//循环结束处处理定时任务
			if(timeout)
			{
				timer_lst.tick();//清理超时连接
				alarm(TIMESLOT);//重新定闹钟
				timeout = false;
			}

		
		
		
	}
	
	//主循环结束，准备退出
	close(epollfd);
	close(listenfd);
	
	//优雅退出
	//强制让当前内存里的日志刷入磁盘
	Log::get_instance()->flush();
	
	sleep(1);
	
	return 0;
}

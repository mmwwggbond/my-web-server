#ifndef LST_TIMER
#define LST_TIMER

#include <unistd.h>
#include <time.h>
#include <netinet/in.h>

class util_timer;

//1.客户端数据结构：把网络连接和它的定时器绑在一起
struct client_data
{
	sockaddr_in address;
	int sockfd;
	util_timer *timer;
};

//2.定时器节点类
class util_timer
{

public:
	util_timer():prev(NULL),next(NULL){}
	
public:
	time_t expire;	//任务的超时时间(绝对时间)
	void (*cb_func)(client_data *);	//任务回调函数(超时了该干嘛，比如关掉socket)
	client_data *user_data;	//指向客户端数据的指针
	
	util_timer *prev;	//指向前一个定时器
	util_timer *next;	//指向后一个定时器

};

//3.定时器管理链表：一个升序的双向链表
class sort_timer_lst
{

public:
	sort_timer_lst():head(NULL),tail(NULL){}
	~sort_timer_lst();
	
	//添加定时器
	void add_timer(util_timer *timer);
	//当客户端有活跃时，延后它的超时时间，并调整它在链表里的位置
	void adjust_timer(util_timer *timer);
	//删除定时器
	void del_timer(util_timer *timer);
	//心跳函数：服务器每次心跳都会调用它，检查并清理过期的定时器
	void tick();
	
private:
	//内部私有函数：重载的添加逻辑
	void add_timer(util_timer *timer, util_timer *lst_head);
	
	util_timer *head;
	util_timer *tail;
	
};

#endif


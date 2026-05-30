#include "http_conn.h"
#include <mysql/mysql.h>

using namespace std;

int http_conn::m_epollfd = -1;   // 定义并初始化为 -1
connection_pool* http_conn::m_connPool = NULL;//静态成员定义

//初始化新接收的链接
void http_conn::init(int sockfd)
{
	m_sockfd = sockfd;
	m_read_idx = 0;
	m_write_idx = 0;
	m_checked_idx = 0;
	m_start_line = 0;
	m_linger = false;
	m_content_length = 0;
	
	//初始化发送进度，防止脏数据导致write()乱跑
	bytes_to_send = 0;
	bytes_have_send = 0;
	
	m_check_state = CHECK_STATE_REQUESTLINE;//默认开始解析一行
	memset(m_read_buf,0,sizeof(m_read_buf));//清空缓存区
	//重置智能指针。这会自动调用Mmap的析构函数，执行munmap释放内存
	m_mapped_file.reset();
}


// 重置状态，不改变 m_sockfd
void http_conn::reset()
{
	m_read_idx = 0;
	m_write_idx = 0;
	m_checked_idx = 0;
	m_start_line = 0;
	m_linger = false;
	m_content_length = 0;
	m_check_state = CHECK_STATE_REQUESTLINE;
	memset(m_read_buf, 0, sizeof(m_read_buf));
	m_mapped_file.reset();
    // 不要修改 m_sockfd		
}

void http_conn::close_conn(int epollfd)//传入epollfd用来把它从监听树上摘下来
{
	if(m_sockfd != -1)
	{
		//1.把文件描述符从epoll树上摘除
		epoll_ctl(epollfd,EPOLL_CTL_DEL,m_sockfd,NULL);
		
		//2.关闭底层的TCP连接
		close(m_sockfd);
		
		//3.[最关键的一步]释放该管家持有的所有大内存资源
		m_mapped_file.reset();
		
		//4.重置状态
		m_sockfd = -1;
	}
}

//修改fd在epoll上的监听事件
void http_conn::modfd(int epollfd, int fd, int ev)
{
	struct epoll_event evt;
	evt.data.fd = fd;
	
	//[关键点]这里除了传入的ev(比如EPOLLIN或EPOLLOUT)
	//还需要按位或(|)上两个极其重要的标志:
	//1.EPOLLET：保持边缘触发模式不变
	//2.EPOLLONESHOT：防止多个线程同时操作同一个fd
	evt.events = ev | EPOLLET |EPOLLONESHOT;
	
	//调用epoll_ctl，动作设置为EPOLL_CTL_MOD(Modify)
	if(epoll_ctl(epollfd, EPOLL_CTL_MOD, fd, &evt) == -1)
	{
		//简单的错误处理，实际项目中可以打印日志
		std::cerr << "modfd error" << std::endl;
	}
}


//主状态机在process中运行
HTTP_CODE http_conn::process()
{

	LINE_STATUS record = LINE_OK;	
	HTTP_CODE ret = NO_REQUEST;
	
	
	//循环调用从状态机切分行，然后交给主状态机,如果解析的是Body阶段，就不再过parse_line了
	while(((m_check_state == CHECK_STATE_CONTENT) && (record == LINE_OK)) || ((record = parse_line()) == LINE_OK))
	{
		char* text = m_read_buf + m_start_line;//text指向这一行的起始位置
		m_start_line = m_checked_idx;//更新起始位置，为解析下一行做准备
	
		//主状态机：根据当前状态，决定这行数据该怎么解析
		switch(m_check_state)
		{
			case CHECK_STATE_REQUESTLINE:
			{
				if(parse_request_line(text))
				{
					cout << "1.请求行解析成功！" << endl;
					cout << m_url << endl;
											
					//请求行解析完了，接下来肯定是头部了，状态转移！
					m_check_state = CHECK_STATE_HEADER;
				}
				else
				{
					cout << "请求行解析失败" << endl;
					return BAD_REQUEST; //解析失败
				}
				break;
			}
			case CHECK_STATE_HEADER:
			{
				if(!parse_headers(text))
				{
					return BAD_REQUEST;
				}
				
				if(text[0] == '\0')
				{	
					//如果Header结束且没有Body,直接去处理请求
					if(m_content_length == 0)return do_request();
					//如果有Body,跳过下面的break,继续循环进入下一个case
				}
				break;
				
			}
			case CHECK_STATE_CONTENT:
			{
				ret = parse_content(text);
				if(ret == GET_REQUEST)return do_request();//Body解析完了，区处理
				record = LINE_OPEN;//数据还没收全，跳出循环继续recv
				break;
			}
		}
	}
	return NO_REQUEST;
}

bool http_conn::read()
{
	if(m_read_idx >= READ_BUFFER_SIZE)return false;
	int bytes_read = 0;
	while(true)
	{
		//往缓冲区后面接着读
		bytes_read = recv(m_sockfd,m_read_buf + m_read_idx,READ_BUFFER_SIZE - m_read_idx,0);
		if(bytes_read == -1)
		{
			if(errno == EAGAIN || errno == EWOULDBLOCK)
			{
				break;//读完了
			}
			return false;
		}
		else if(bytes_read == 0)
		{
			return false;//对方关闭连接
		}
		m_read_idx += bytes_read;
	}
	return true;
}

//当process()中m_check_state是CHECK_STATE_REQUESTLINE时，会调用parse_request_line提取方法和URL
//提取成功后将状态置为CHECK_STATE_HEADER去解析接下来的请求头，直到遇到空行结束
//从状态机,负责切分出完整的行
LINE_STATUS http_conn::parse_line()
{
	char temp;
	for(; m_checked_idx < m_read_idx; ++m_checked_idx)
	{
		temp = m_read_buf[m_checked_idx];
		
		//如果遇到了回车符\r
		if(temp == '\r')
		{
			//如果\r是最后一个字符，说明数据没有收全，等下次epoll触发
			if(m_checked_idx + 1 == m_read_idx)
			{
				return LINE_OPEN;
			}
			
			//如果后面是\n,说明找到了完整的一行
			else if(m_read_buf[m_checked_idx + 1] == '\n')
			{
				m_read_buf[m_checked_idx++] = '\0'; //把\r换成\0,截断字符串
				m_read_buf[m_checked_idx++] = '\0'; //把\n换成\0
				return LINE_OK;
			}
			//如果\r后面跟着的不是\n,说明协议格式不对
			return LINE_BAD;
		}
		// 兼容处理：有时候某些客户端可能只发\n
		else if(temp == '\n')
		{
			//有时候只发\n过来，也要兼容处理
			if(m_checked_idx > 0 && m_read_buf[m_checked_idx -1] == '\r')
			{
				m_read_buf[m_checked_idx - 1] = '\0';
				m_read_buf[m_checked_idx++] = '\0';
				return LINE_OK;
			}
			return LINE_BAD;
		}
	}
	//整个m_read_buf都找完了还没找到\r\n,说明数据不够，继续等
	return LINE_OPEN;
}

//text就是上一段切出来的字符串首地址（比如m_read_buf + start_line）
//专门解析HTTP请求的第一行，提取出：你是谁？你要干嘛？你用什么协议？
bool http_conn::parse_request_line(char* text)
{
	//1.找第一个空格或制表符
	char* url_ptr = strpbrk(text," \t");//返回text中第一次出现\t的位置
	if(!url_ptr)return false; //连空格都没有，肯定格式错了
	
	//把第一个空格变成\0，这样text就被截断成了"GET"
	*url_ptr++ = '\0';
	m_method = text; //直接赋值给method
	
	//跳过可能存在的多个连续空格(strspn用于跨过指定的字符)
	url_ptr += strspn(url_ptr," \t");//返回整数(有多少个连续的\t)
	
	//2.找第二个空格，用来分离URL和HTTP版本
	char* version_ptr = strpbrk(url_ptr," \t");
	if(!version_ptr)return false;
	
	//把第二个空格变成\0，这样url_ptr就只剩下"/index.html"
	*version_ptr++ = '\0';
	version_ptr += strspn(version_ptr," \t"); //跳过多余空格
	
	m_url = url_ptr;
	m_version = version_ptr;
	
	//--------------------------------------------------------------------------------------------
	
	/*如果不去掉，后续 do_request() 中拼接文件路径时会变成 /home/.../root/http://www.example.com/index.html，导致文件找不到。

	所以这段代码的作用是：将绝对 URL 转换为服务器本地的相对路径，增强兼容性。*/
	
	//3.处理带http://或https://前缀的代理请求
	if(strncasecmp(m_url.c_str(),"http://",7)==0)//比较url的前7个字符是否跟http://一致
	{
		const char* path = strchr(m_url.c_str() + 7,'/');//返回m_url第7个字符之后第一次出现/的位置
		if(path)
		{
			m_url = path;
		}
		else m_url = "/";
	}
	else if(strncasecmp(m_url.c_str(),"https://",8) == 0)
	{
		const char* path = strchr(m_url.c_str() + 8,'/');
		if(path)
		{
			m_url = path;
		}
		else m_url = "/";
	}
	
	
	//--------------------------------------------------------------------------------------------
	
	
	//URL必须以/开头
	if(m_url.empty() || m_url[0] != '/')return false;
	
	return true;
}

//1.判断是不是空行：如果是空行，说明解析完成了
//2.找冒号：分割key和value
//3.保存关键信息：比如Connection(决定是长连接还是短连接)或者Content-Length(POST请求才有)
//解析请求行之后的每一行，直到遇到空行
bool http_conn::parse_headers(char* text)
{
	//如果是空行，第一个字符直接就是\0(因为前一步把\r\n变成了\0\0)
	//1.遇到空行代表整个HTTP Header解析完成了
	if(text[0] == '\0')
	{
		if(m_content_length != 0)
		{
			//如果有Body内容，状态机转入解析Content状态
			m_check_state = CHECK_STATE_CONTENT;
			return true;
		}
		return true;//没Body,Header解析也算成功
	}
	//2.解析具体的Header字段
	//比如：Connection: keep-alive
	if(strncasecmp(text,"Connection:",11) == 0)
	{
		text += 11;//跳过"Connection:"
		text += strspn(text," \t");//跳过空格
		m_linger = (strcasecmp(text,"keep-alive") == 0);//记录是否保持连接
	}
	//比如：127.0.0.1:9006
	else if(strncasecmp(text,"Host:",5) == 0)
	{
		text += 5;
		text += strspn(text," \t");
		m_host = text;//记录主机名
	}
	else if(strncasecmp(text,"Content-Length:",15) == 0)
	{
		text += 15;//跳过Content-Length
		text += strspn(text," \t");//跳过空格
		m_content_length = atoi(text);//把Content-Length:后面的数字赋值给m_content_length
	}
	//如果是你不关心的Header,可以直接忽略
	else
	{
		//cout << "忽略不关心的头部" << endl;
	}
	
	return true;
}

HTTP_CODE http_conn::parse_content(char* text)
{
	//判断缓冲区里的数据是否已经涵盖了完整的Body
	if(m_read_idx >= (m_content_length + m_checked_idx))
	{
		text[m_content_length] = '\0';//强行截断，方便处理字符串
		m_string = text;//此时m_string存着"user=123&password=456"
		return GET_REQUEST;
	}
	return NO_REQUEST;
}

//回复浏览器函数
HTTP_CODE http_conn::do_request()
{

	if(m_connPool == NULL)
	{
		cout << "致命错误：m_connPool是空的" << endl;
		return INTERNAL_ERROR;
	}	
	
	printf("DEBUG: m_url=%s,m_string=%s\n",m_url.c_str(),m_string);
	printf("【调试】进入 do_request, URL: %s\n", m_url.c_str());
	//设置网站的根目录(root文件跟可执行文件在同一级目录)
	const char* doc_root = "/home/mm/testsocket/server2/root";
	
	
	//------------------------------------------------------------------
	//POST注册请求处理
	//------------------------------------------------------------------
	
	if(m_method == "POST" && m_url == "/register")
	{
		char name[100],password[100];
		if(sscanf(m_string,"user=%99[^&]&password=%99s",name,password) == 2)
		{
			MYSQL *mysql = NULL;
			connectionRAII mysqlcon(&mysql,m_connPool);

			// 转义用户输入，防止 SQL 注入
			char escaped_name[256], escaped_password[256];
			mysql_real_escape_string(mysql, escaped_name, name, strlen(name));
			mysql_real_escape_string(mysql, escaped_password, password, strlen(password));

			//1.先查询用户名是否已经存在
			char sql_query[768];
			snprintf(sql_query, sizeof(sql_query),
			         "SELECT username FROM user WHERE username='%s'", escaped_name);

			if(mysql_query(mysql,sql_query) == 0)
			{
				MYSQL_RES *res = mysql_store_result(mysql);
				if(mysql_num_rows(res) > 0)
				{
					//用户名已经存在，跳转到注册失败页面(或重新注册)
					m_url = "/registerError";
					mysql_free_result(res);
				}
				else
				{
					//用户名不存在，释放上一次查询的结果集，执行插入操作
					mysql_free_result(res);

					char sql_insert[768];
					// 使用 SHA2 哈希存储密码，不存明文
					snprintf(sql_insert, sizeof(sql_insert),
					         "INSERT INTO user(username,passwd) VALUES('%s',SHA2('%s',256))",
					         escaped_name, escaped_password);

					if(mysql_query(mysql,sql_insert) == 0)
					{
						//注册成功，跳转到登陆页面
						m_url = "/welregi";
					}
					else
					{
						//数据库插入失败（如数据库断开等）
						m_url = "/registerError";
					}
				}
			}
		}
	}
	
	//------------------------------------------------------------------
	//第一阶段：业务逻辑处理(POST请求登陆校验)
	//------------------------------------------------------------------
	if(m_method == "POST" && m_url == "/log")
	{
		char name[100],password[100];

		//从m_string中解析出用户名和密码
		// 这里的 "user=" 和 "password=" 必须和 HTML 里的 <input name="..."> 一致
		if (sscanf(m_string, "user=%99[^&]&password=%99s", name, password) == 2)
		{

			// 初始化 MySQL 句柄
			MYSQL *mysql = NULL;

			//RAII自动获取连接
			connectionRAII mysqlcon(&mysql,m_connPool);

			if (mysql == NULL)
			{
                		printf("!!! 致命错误 !!! 从连接池拿到的 mysql 指针是空的！\n");
				return INTERNAL_ERROR;
			}

			// 转义用户输入，防止 SQL 注入
			char escaped_name[256], escaped_password[256];
			mysql_real_escape_string(mysql, escaped_name, name, strlen(name));
			mysql_real_escape_string(mysql, escaped_password, password, strlen(password));

			//构造SQL语句，使用 SHA2 哈希比对密码
			char sql[768];
			snprintf(sql, sizeof(sql),
			         "SELECT username FROM user WHERE username='%s' AND passwd=SHA2('%s',256)",
			         escaped_name, escaped_password);

			//执行查询
			if(mysql_query(mysql,sql) == 0)
			{


				MYSQL_RES *res = mysql_store_result(mysql);
				if(res != NULL)
				{
					if(mysql_num_rows(res) > 0)m_url = "/welcome";
					else m_url = "/logError";
					mysql_free_result(res);
				}

			}
			//块结束时，mysqlcon析构，自动归还连接给m_connPool

		}

	}
	
	//------------------------------------------------------------------
	//第二阶段：路径映射（决定最终发哪个文件给浏览器）
	//------------------------------------------------------------------
	//清空并重新构建真实文件路径
	//先把"/home/mm/testsocket/server2/root"拷贝进m_real_file
	memset(m_real_file,0,sizeof(m_real_file));
	strcpy(m_real_file,doc_root);
	
	//统一拼接路径
	// 统一在这里拼接路径，不要在上面的逻辑里乱拼
    	if (m_url == "/welcome") 
        	strcat(m_real_file, "/welcome.html");
    	else if (m_url == "/logError") 
        	strcat(m_real_file, "/logError.html");
    	else if (m_url == "/log") 
        	strcat(m_real_file, "/log.html");
    	else if (m_url == "/register") 
        	strcat(m_real_file, "/register.html");
    	else if (m_url == "/") 
        	strcat(m_real_file, "/judge.html");
    	else if (m_url == "/first")
        	strcat(m_real_file, "/first.html");
    	else if (m_url == "/second")
        	strcat(m_real_file, "/second.html");
        else if (m_url == "/registerError")
        	strcat(m_real_file, "/registerError.html");
        else if (m_url == "/welregi")
        	strcat(m_real_file, "/welregi.html");
    	else 
        	strcat(m_real_file, m_url.c_str()); // 处理带后缀的文件如 .jpg
        	
        //打印出来确认路径
        printf("DEBUG: Final path to send: %s\n", m_real_file);
        
        //------------------------------------------------------------------
	//第三阶段：文件属性检查与内存映射
	//------------------------------------------------------------------
        //此时m_real_file里面存的可能是"/home/mm/testsocket/server2/root/judge.html"
	cout << "正在寻找文件: " << m_real_file << endl; 
	//4.查户口：使用stat函数检查文件
	if(stat(m_real_file,&m_file_stat) < 0)
	{
		return NO_RESOURCE;//找不到文件！(对应HTTP404)
	}
	//5.判断权限：是不是别人不准读的文件
	//S_IROTH代表“其他用户是否有Read权限”
	if(!(m_file_stat.st_mode & S_IROTH))
	{
		return FORBIDDEN_REQUEST;//没权限读！（对应HTTP 403）
	}
	//6.判断类型：是不是个文件
	//Web服务器只能给浏览器发具体的文件，不能发一个文件夹过去
	if(S_ISDIR(m_file_stat.st_mode))
	{
		return BAD_REQUEST;//请求错误（对应HTTP 400）
	}
	//7.mmap内存映射
	//映射长度不能为0：如果文件大小为0,mmap会失败(返回MAP_FAILED)
	if(m_file_stat.st_size == 0)
	{
		return NO_RESOURCE;
	}
	//步骤A：以只读方式(O_RDONLY)打开文件，拿到文件描述符fd
	int fd = open(m_real_file,O_RDONLY);
	if(fd < 0)
	{
		return NO_RESOURCE;//找不到文件
	}
	//步骤B：mmap映射
	//m_file_address = (char*)mmap(0,m_file_stat.st_size,PROT_READ,MAP_PRIVATE,fd,0);
	//使用try-catch捕获RAII类里抛出的异常
	try
	{
		//创建新的Mmap对象，智能指针接管它
		//如果文件大小为0或者mmap失败，这里会直接抛出异常，跳入catch块
		m_mapped_file.reset(new Mmap(m_file_stat.st_size,PROT_READ,MAP_PRIVATE,fd,0,nullptr));
	}catch(const std::exception& e)
	{
		//捕获在Mmap构造函数里throw的错误
		cout << "Mmap失败：" << e.what() << endl;
		close(fd);
		return INTERNAL_ERROR;//优雅地返回500内部错误
	}
	
	//步骤C：映射完了，磁盘上的文件和内存已经连通，fd就可以关掉了
	close(fd);
	
	return FILE_REQUEST;

}

//
bool http_conn::process_write(HTTP_CODE ret)
{
	//1.响应头(Response header):告诉浏览器这个包裹是啥状态（200还是404）、装了多长(m_content_length)、发完要不要断开连接（m_linger)
	//2.响应体(Response Body):mmap映射的网页数据
	switch(ret)
	{
		case INTERNAL_ERROR:
			{
				//500服务器内部错误
				add_status_line(500,"Internal Server Error");
				add_headers(strlen("Internal Error"));
				add_response("%s", "Internal Error");
				break;
			}
		case BAD_REQUEST:
			{
				//400语法错误
				add_status_line(400, "Bad Request");
				add_headers(strlen("Bad Ruquest"));
				add_response("%s", "Bad Request");
				break;
			}
		case NO_RESOURCE:
			{
				//404找不到文件
				add_status_line(404, "Not Found");
				const char* error_html = "<html><body><h1>404 Not Found</h1></body></html>";
				add_headers(strlen(error_html));
				add_response("%s", error_html);
				break;
			}
		case FILE_REQUEST:
			{
				//200 OK成功找到文件
				add_status_line(200,"OK");
				if(m_file_stat.st_size != 0)
				{
					//1.先拼头部
					add_headers(m_file_stat.st_size);
					//2.将头部信息装入第一辆小推车
					m_iv[0].iov_base = m_write_buf;
					m_iv[0].iov_len = m_write_idx;
					//3.将Mmap里的文件数据装入第二辆小推车
					m_iv[1].iov_base = m_mapped_file->Addr();	//依赖RAII类
					m_iv[1].iov_len = m_file_stat.st_size;
					m_iv_count = 2;	//有两块内存要发送
					
					bytes_to_send = m_iv[0].iov_len + m_iv[1].iov_len;
					bytes_have_send = 0;
					
					return true;
				}
				else
				{
					//如果文件存在但是空的
					const char* ok_string = "<html><body></body></html>";
					add_headers(strlen(ok_string));
					add_response("%s", ok_string);
				}
				break;
			}
		default: return false;
	}
	//走到这里说明是出了错的（404/400等），没有文件要发，只有头部和简单的报错文字
	m_iv[0].iov_base = m_write_buf;
	m_iv[0].iov_len = m_write_idx;
	m_iv_count = (ret == FILE_REQUEST) ? 2 : 1;
	
	//统一计算总共要发的字节数
	bytes_to_send = m_iv[0].iov_len;
	if(ret == FILE_REQUEST)
	{
		bytes_to_send += m_iv[1].iov_len;
	}
	bytes_have_send = 0;
	
	return true;
}

//最核心的打字机：往写缓冲区追加格式化字符串
bool http_conn::add_response(const char* format, ...)
{
	if(m_write_idx >= WRITE_BUFFER_SIZE)
	{
		return false;	//缓冲区满了
	}
	va_list arg_list;
	va_start(arg_list,format);
	//vsnprintf会安全地把参数按照format填入缓冲区
	//把 format 和后面的可变参数按照格式“打印”到 m_write_buf 这个数组里，同时保证最多写 1024 个字符（防止溢出），并返回实际写入了多少个字符（不包括结尾的 \0）。
	int len = vsnprintf(m_write_buf + m_write_idx, WRITE_BUFFER_SIZE - 1 - m_write_idx, format, arg_list);
	if(len >= (WRITE_BUFFER_SIZE - 1 - m_write_idx))
	{
		va_end(arg_list);
		return false;	//越界报错
	}
	m_write_idx += len;
	va_end(arg_list);
	return true;
}


//拼状态行	形参为（状态码，标题）：专门写HTTP/1.1 200 OK\r\n
bool http_conn::add_status_line(int status, const char* title)
{
	return add_response("%s %d %s\r\n","HTTP/1.1",status,title);
}


//拼通用头部(长度 + 长短连接 + Content-Type + 空行)
bool http_conn::add_headers(int content_len)
{
	return add_content_length(content_len) && add_linger() && add_content_type() && add_blank_line();
}


//形参为（长度），专门写Content-Length: 1024\r\n
bool http_conn::add_content_length(int content_len)
{
	return add_response("Content-Length: %d\r\n", content_len);
}


//专门写Connection: keep-alive\r\n
bool http_conn::add_linger()
{
	return add_response("Connection: %s\r\n",(m_linger == true) ? "keep-alive" : "close");
}


//专门写最后的那个空行\r\n（极其重要，标志着头部结束）
bool http_conn::add_blank_line()
{
	return add_response("%s", "\r\n");
}

//根据文件后缀名返回对应的 MIME 类型
const char* http_conn::get_mime_type()
{
	const char* filename = m_real_file;
	const char* dot = strrchr(filename, '.');
	if (!dot || dot == filename) return "application/octet-stream";

	if (strcasecmp(dot, ".html") == 0 || strcasecmp(dot, ".htm") == 0)
		return "text/html; charset=utf-8";
	if (strcasecmp(dot, ".css") == 0)
		return "text/css; charset=utf-8";
	if (strcasecmp(dot, ".js") == 0)
		return "application/javascript; charset=utf-8";
	if (strcasecmp(dot, ".json") == 0)
		return "application/json; charset=utf-8";
	if (strcasecmp(dot, ".jpg") == 0 || strcasecmp(dot, ".jpeg") == 0)
		return "image/jpeg";
	if (strcasecmp(dot, ".png") == 0)
		return "image/png";
	if (strcasecmp(dot, ".gif") == 0)
		return "image/gif";
	if (strcasecmp(dot, ".ico") == 0)
		return "image/x-icon";
	if (strcasecmp(dot, ".svg") == 0)
		return "image/svg+xml";
	if (strcasecmp(dot, ".txt") == 0)
		return "text/plain; charset=utf-8";
	if (strcasecmp(dot, ".xml") == 0)
		return "application/xml; charset=utf-8";
	if (strcasecmp(dot, ".pdf") == 0)
		return "application/pdf";

	return "application/octet-stream";
}

//专门写Content-Type响应头
bool http_conn::add_content_type()
{
	return add_response("Content-Type: %s\r\n", get_mime_type());
}


//
bool http_conn::write()
{
	//每次writev之后，都要根据temp（本次发的字节数）来更新进度
	int temp = 0;
	
	//如果总共要发送的长度为0,说明没活干了，直接重置
	if(bytes_to_send == 0)
	{
		//
		m_mapped_file.reset();
		modfd(m_epollfd, m_sockfd, EPOLLIN); //改回监听读
		reset();//重置管家状态
		return true;
	}
	
	while(true)
	{
		//集中写：把两辆小推车里的货发出去
		temp = writev(m_sockfd, m_iv, m_iv_count);
		
		if(temp <= -1)
		{
			//如果是因为缓冲区满了(EAGAIN)，那就等下一次EPOLLOUT再试
			if(errno == EAGAIN)
			{
				modfd(m_epollfd, m_sockfd, EPOLLOUT);
				return true;
			}
			//真正的错误
			m_mapped_file.reset();
			return false;
		}
		
		//更新进度条
		bytes_have_send += temp;//进度条往前走
		bytes_to_send -= temp;//剩下要发的减少
		
		//-----------------------------------------------------------------------------------------
		//[难点：调整小推车指针]
		//如果第一辆车(响应头)发完了
		if(bytes_have_send >= m_write_idx)
		{
			//此时：响应头（第一辆车）已经彻底发完了
			//1.把第一辆车清空，下次不用发它了
			m_iv[0].iov_len = 0;
			
			//调整第二辆车（文件）的“发货起点”
			//第二辆车的起点 = 文件起始地址 + （已经发的总数 - 头部的长度）
			//		文件基地址 + （总共发了多少 - 第一辆车的总长度）
			//m_write_idx：总长度
			m_iv[1].iov_base = m_mapped_file->Addr() + (bytes_have_send - m_write_idx);
			
			//3.调整第二辆车还要发多少
			m_iv[1].iov_len = bytes_to_send;
		}
		else
		{
			//此时：第一辆车（响应头）都还没发完
			
			//1.调整第一辆车的起点
			m_iv[0].iov_base = m_write_buf + bytes_have_send;
			
			//2.调整第一辆车还剩多少没发
			m_iv[0].iov_len = m_iv[0].iov_len - temp;
		}
		//-----------------------------------------------------------------------------------------
		
		if(bytes_to_send <= 0)
		{
			m_mapped_file.reset();
			modfd(m_epollfd,m_sockfd,EPOLLIN);	//发完收工，改回监听读
			
			if(m_linger)
			{
				//如果是长连接(keep-alive)
				reset();	//仅仅重置状态，不关连接
				return true;
			}
			else
			{
				return false;	//返回false告诉main关掉连接
			}
		}
	}
}

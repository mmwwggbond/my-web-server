#ifndef HTTPCONNECTION_H
#define HTTPCONNECTION_H

#include <unistd.h>
#include <sys/epoll.h>
#include <string>
#include <string.h>
#include <cstring>
#include <iostream>
#include <cstdlib>
#include <sys/stat.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <netdb.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <memory>
#include <sys/uio.h>	//为iovec提供支持
#include <stdarg.h>	//使用va_list和vanprintf，把想写的字符串，安全地塞进m_write_buf里，并自动更新m_write_idx。
#include <atomic>
#include "mmap_raii.h"
#include "sql_connection_pool.h"

//将之前写的枚举移到这里
enum METHOD
{
	GET = 0,
	POST
};
enum CHECK_STATE
{
	CHECK_STATE_REQUESTLINE = 0,
	CHECK_STATE_HEADER,
	CHECK_STATE_CONTENT	//解析请求体状态
};
enum HTTP_CODE
{
	NO_REQUEST,
	GET_REQUEST,
	BAD_REQUEST,
	NO_RESOURCE,//找不到文件
	FORBIDDEN_REQUEST,//没权限
	FILE_REQUEST,//成功映射文件
	INTERNAL_ERROR
};
enum LINE_STATUS
{
	LINE_OK = 0,
	LINE_BAD,
	LINE_OPEN
};

class http_conn
{
	public:
		static const int WRITE_BUFFER_SIZE =  1024;//写缓冲区大小
		static const int READ_BUFFER_SIZE = 2048;//读取缓冲区大小
		static int m_epollfd;//所有的socket都注册在同一个epoll上
	
	public:
		http_conn(){}
		~http_conn(){}
		
		//初始化新接收的链接
		void init(int sockfd);
		
		// 重置状态，不改变 m_sockfd
		void reset();  
		
		//优雅关闭
		void close_conn(int epollfd);//传入epollfd用来把它从监听树上摘下来
		
		//负责recv数据直到读完
		bool read();
		//负责解析读到的数据(核心状态机)
		HTTP_CODE process();
		//负责发送数据
		bool write();
		//回复浏览器
		HTTP_CODE do_request();
		
		char* get_address()
		{
			return m_mapped_file ? m_mapped_file->Addr() : nullptr;
		}
		
		int get_file_size()
		{
			return m_file_stat.st_size;
		}
		
		//---------------------------------------------
		//给main函数留的获取推车数据的接口
		struct iovec* get_iv(){return m_iv;}
		int get_iv_count(){return m_iv_count;}
		bool is_linger(){return m_linger;}	//判断要不要断开连接
		
		//动态拼接响应头
		bool process_write(HTTP_CODE ret);
		//---------------------------------------------
		
		char m_read_buf[READ_BUFFER_SIZE];//专属读缓冲区
		
		
		//修改fd在epoll上的监听事件
		void modfd(int epollfd, int fd, int ev);
		
		//数据库连接池实例化对象,静态成员声明
		static connection_pool *m_connPool;
		
		
		
		
	private:
		//将三个解析函数作为私有成员函数放入类中
		LINE_STATUS parse_line();
		bool parse_request_line(char* text);
		bool parse_headers(char* text);
		HTTP_CODE parse_content(char* text);

		//根据文件扩展名返回 MIME 类型
		const char* get_mime_type();
		
		
		
	private:
		int m_sockfd;//这个http_conn负责的通信socket
		
		
		int m_read_idx;//标识缓冲区内已经读入的数据末尾
		int m_checked_idx;//当前正在分析的字符位置
		int m_start_line;//当前正在解析的行的起始位置
		
		CHECK_STATE m_check_state;//主状态机当前处在什么状态
		
		//--------------------------------
		
		std::string m_method;
		std::string m_url;
		std::string m_version;
		
		//记录body的信息(CHECK_STATE_CONTENT)
		int m_content_length;//存储Content-Length的数量
		char *m_string;//指向请求体数据的起始位置
		
		//--------------------------------
		
		bool m_linger;//是否保持连接(Connection:keep-alive)
		std::string m_host;//存储主机名
		//int m_content_length;//存储正文长度(如果有),Content-Length的数值
		
		//---------------------------------
		char m_real_file[200];//存完整的文件路径
		struct stat m_file_stat;//存文件的状态信息（大小等）
		std::unique_ptr<Mmap> m_mapped_file;//存mmap映射后的内存首地址
		
		//---------------------------------
		char m_write_buf[WRITE_BUFFER_SIZE];	//写缓冲区
		int m_write_idx;	//记录当前写到了哪个位置
		/*
			struct iovec {
    			void  *iov_base;   // 内存块起始地址
    			size_t iov_len;    // 内存块长度
};
		*/
		//HTTP响应最多由两个内存块组成：头部（第一块）和文件内容（第二块）。如果发生错误（如 404），则只有头部（第一块），没有第二块。
		struct iovec m_iv[2]; //为wirtev集中写准备的小推车。因为要发头+文件两块内存，所以数组大小是2。
		int m_iv_count; 	//记录要推几辆车（如果是404错误，就没有文件，只推1辆车发个报错头就行）
		
		
		int bytes_to_send;	//剩余发送的总字节数
		int bytes_have_send;	//已经发送的总字节数


		//打字机。写一个底层的拼接函数，像C语言的printf一样好用，能接收不定长参数（比如%s %d）
		bool add_response(const char* format, ...);
		//形参为（状态码，标题）：专门写HTTP/1.1 200 OK\r\n
		bool add_status_line(int status, const char* title);
		//拼通用头部(长度 + 长短连接 + Content-Type + 空行)
		bool add_headers(int content_len);
		//形参为（长度），专门写Content-Length: 1024\r\n
		bool add_content_length(int content_len);
		//专门写Connection: keep-alive\r\n
		bool add_linger();
		//专门写Content-Type: text/html\r\n
		bool add_content_type();
		//专门写最后的那个空行\r\n（极其重要，标志着头部结束）
		bool add_blank_line();
};

#endif

#ifndef LOG_H
#define LOG_H

#include <stdio.h>
#include <iostream>
#include <string>
#include <stdarg.h>
#include <pthread.h>
#include <time.h>
#include <sys/time.h>
#include <cstring>
#include "block_queue.h"

using namespace std;

class Log
{
	
public:
	//C++11以后，使用局部静态变量懒汉模式是线程安全的
	static Log *get_instance()
	{
		static Log instance;
		return &instance;
	}	
	
	//异步写日志的辅助线程函数
	static void* flush_log_thread(void *args)
	{
		Log::get_instance()->async_write_log();
		return NULL;
	}
	
	//初始化日志文件、缓冲区大小、最大行数以及是否开启异步
	bool init(const char *file_name, int log_buf_size = 8192, int split_lines = 5000000, int max_queue_size = 0);
	
	//记录日志的核心入口
	void write_log(int level, const char *format, ...);
	
	//强制刷新缓冲区
	void flush(void);
	
private:
	Log();
	virtual ~Log();
	void *async_write_log()
	{
		string single_log;
		//从阻塞队列中取出一个日志string,写入文件
		while(m_log_queue->pop(single_log))
		{
			pthread_mutex_lock(m_mutex);
			fputs(single_log.c_str(),m_fp);
			
			fflush(m_fp);
			
			pthread_mutex_unlock(m_mutex);
		}
		return NULL;
	}
	
private:
	char dir_name[128];//路径名
	char log_name[128];//log文件名
	int m_split_lines;//日志最大行数
	int m_log_buf_size;//日志缓冲区大小
	long long m_count;//日志行数记录
	int m_today;	//按天分类，记录当前时间是哪一天
	FILE *m_fp;	//打开log的文件指针
	char *m_buf;
	block_queue<string> *m_log_queue;//阻塞队列
	bool m_is_async;	//是否异步标志位
	pthread_mutex_t *m_mutex;
	
};

//四个宏，代码中能直接调用的“工具”
#define LOG_DEBUG(format,...) Log::get_instance()->write_log(0,format,##__VA_ARGS__)
#define LOG_INFO(format,...) Log::get_instance()->write_log(1,format,##__VA_ARGS__)
#define LOG_WARN(format,...) Log::get_instance()->write_log(2,format,##__VA_ARGS__)
#define LOG_ERROR(format,...) Log::get_instance()->write_log(3,format,##__VA_ARGS__)

#endif

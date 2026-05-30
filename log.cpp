#include "log.h"

//如果是异步模式，write_log只是把字符串拼好扔进队列；如果不是，则直接加锁写文件

using namespace std;

Log::Log()
{
	m_count = 0;
	m_is_async = false;
	m_mutex = new pthread_mutex_t;
	pthread_mutex_init(m_mutex,NULL);
}

Log::~Log()
{
	if(m_fp != NULL)
	{
		fclose(m_fp);
	}
	delete m_mutex;
}

//初始化日志文件、缓冲区大小、最大行数以及是否开启异步
bool Log::init(const char *file_name, int log_buf_size, int split_lines, int max_queue_size)
{
	m_log_buf_size = log_buf_size;
	m_buf = new char[m_log_buf_size];
	memset(m_buf,'\0',m_log_buf_size);
	m_split_lines = split_lines;
	
	time_t t = time(NULL);
	struct tm *sys_tm = localtime(&t);
	struct tm my_tm = *sys_tm;
	
	const char *p = strrchr(file_name,'/');
	char log_full_name[256] = {0};
	
	if(p == NULL)
	{
		snprintf(log_full_name,255,"%d_%02d_%02d_%s",my_tm.tm_year + 1900,my_tm.tm_mon + 1,my_tm.tm_mday,file_name);
	}
	else
	{
		strcpy(log_name,p + 1);
		strncpy(dir_name,file_name,p - file_name + 1);
		snprintf(log_full_name,255,"%s%d_%2d_%2d_%s",dir_name,my_tm.tm_year + 1900,my_tm.tm_mon + 1,my_tm.tm_mday,log_name);
	}
	
	m_today = my_tm.tm_mday;
	m_fp = fopen(log_full_name,"a");
	if(m_fp == NULL)return false;
	
	//如果设置了max_queue_size,则开启异步模式
	if(max_queue_size >= 1)
	{
		m_is_async = true;
		m_log_queue = new block_queue<string>(max_queue_size);
		pthread_t tid;
		//创建一个后台线程，专门从队列里取日志往磁盘写
		pthread_create(&tid,NULL,flush_log_thread,NULL);
	}
	
	return true;
}
	
//记录日志的核心入口
void Log::write_log(int level, const char *format, ...)
{
	struct timeval now = {0,0};
	gettimeofday(&now,NULL);
	time_t t = now.tv_sec;
	struct tm*sys_tm = localtime(&t);
	struct tm my_tm = *sys_tm;
	char s[16] = {0};
	switch(level)
	{
		case 0:
			strcpy(s,"[debug]:");
			break;
		case 1:
			strcpy(s,"[info]:");
			break;
		case 2:
			strcpy(s,"[warn]:");
			break;
		case 3:
			strcpy(s,"[errno]:");
			break;
		default:
			strcpy(s,"[info]:");
			break;
	}
	
	pthread_mutex_lock(m_mutex);
	m_count++;
	
	//检查日期是否变更，或者文件行数是否超过限制，需要切分文件
	if(m_today != my_tm.tm_mday || m_count % m_split_lines == 0)
	{
		char new_log[256] = {0};
		fflush(m_fp);
		fclose(m_fp);
		char tail[16] = {0};
		snprintf(tail, 16, "%d_%02d_%02d_", my_tm.tm_year + 1900, my_tm.tm_mon + 1, my_tm.tm_mday);
		if(m_today != my_tm.tm_mday)
		{
			snprintf(new_log, 255, "%s%s%s", dir_name, tail, log_name);
			m_today = my_tm.tm_mday;
			m_count = 0;
		}
		else
		{
			snprintf(new_log, 255, "%s%s%s.%lld", dir_name, tail, log_name, m_count / m_split_lines);
		}
		m_fp = fopen(new_log,"a");
		if (m_fp == NULL)
		{
			// 打开新日志文件失败，回退到 stderr 防止丢失日志
			fprintf(stderr, "Log: failed to open new log file %s, fallback to stderr\n", new_log);
			m_fp = stderr;
		}
	}
	pthread_mutex_unlock(m_mutex);
	
	va_list valst;
	va_start(valst,format);
	string log_str;
	
	pthread_mutex_lock(m_mutex);
	//写入具体的时间格式
	int n = snprintf(m_buf, 48, "%d-%02d-%02d %02d:%02d:%02d.%06ld %s ",
                     my_tm.tm_year + 1900, my_tm.tm_mon + 1, my_tm.tm_mday,
                     my_tm.tm_hour, my_tm.tm_min, my_tm.tm_sec, now.tv_usec, s);
                     
        //限制写入长度，防止m_buf越界
        //m_log_buf_size - n - 2是为了留出位置给\n和\0
	int m = vsnprintf(m_buf + n, m_log_buf_size - n - 2, format, valst);
	
	//如果日志太长被截断了，调整m的值
	if(m >= m_log_buf_size - n - 2)
	{
		m = m_log_buf_size - n - 2;
	}
	
	m_buf[n + m] = '\n';
	m_buf[n + m + 1] = '\0';
	log_str = m_buf;
	pthread_mutex_unlock(m_mutex);
	
	//如果是异步且队列未满，推入队列；否则同步写入
	if(m_is_async && !m_log_queue->full())
	{
		m_log_queue->push(log_str);
	}
	else
	{
		pthread_mutex_lock(m_mutex);
		fputs(log_str.c_str(),m_fp);
		pthread_mutex_unlock(m_mutex);
	}
	va_end(valst);
	
}

//强制刷新缓冲区
void Log::flush(void)
{
	pthread_mutex_lock(m_mutex);
	fflush(m_fp);
	pthread_mutex_unlock(m_mutex);
}

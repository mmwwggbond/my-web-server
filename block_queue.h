#ifndef BLOCK_QUEUE_H
#define BLOCK_QUEUE_H

#include <iostream>
#include <stdlib.h>
#include <pthread.h>
#include <sys/time.h>
#include <vector>
#include <queue>

//通用的模板阻塞队列，用于存放日志信息
template <class T>
class block_queue
{

public:
	block_queue(int max_size = 1000)
	{
		if(max_size <= 0)exit(-1);
		m_max_size = max_size;
		pthread_mutex_init(&m_mutex,NULL);
		pthread_cond_init(&m_cond,NULL);
	}
	
	~block_queue()
	{
		pthread_mutex_lock(&m_mutex);
		pthread_mutex_unlock(&m_mutex);
		pthread_mutex_destroy(&m_mutex);
		pthread_cond_destroy(&m_cond);
	}
	
	//往队列加日志（生产者）
	bool push(const T &item)
	{
		pthread_mutex_lock(&m_mutex);
		if(m_queue.size() >= m_max_size)
		{
			pthread_cond_broadcast(&m_cond);
			pthread_mutex_unlock(&m_mutex);
			return false;
		}
		
		m_queue.push(item);
		pthread_cond_broadcast(&m_cond);
		pthread_mutex_unlock(&m_mutex);
		return true;
	}
	
	//从队列拿日志（消费者）
	bool pop(T &item)
	{
		pthread_mutex_lock(&m_mutex);
		while(m_queue.size() <= 0)
		{
			//如果队列为空，等待条件变量
			if(0 != pthread_cond_wait(&m_cond,&m_mutex))
			{
				pthread_mutex_unlock(&m_mutex);
				return false;
			}
		}
		item = m_queue.front();
		m_queue.pop();
		pthread_mutex_unlock(&m_mutex);
		return true;
	}
	
	bool full()
	{
		pthread_mutex_lock(&m_mutex);
		bool res = (m_queue.size() >= m_max_size);
		pthread_mutex_unlock(&m_mutex);
		return res;
	}
	
private:
	pthread_mutex_t m_mutex;
	pthread_cond_t m_cond;
	std::queue<T> m_queue;
	int m_max_size;

};


#endif

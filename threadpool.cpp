#include "threadpool.h"

using namespace std;

void ThreadPool::workerLoop()
{
	while(true)
	{	
		std::function<void()> task;
		{
			std::unique_lock<mutex>lock(m_mux);
			m_cv.wait(lock,[this]()
			{
				return m_done || !m_tasks.empty();
			});
			if(m_done && m_tasks.empty())
			{
				return;
			}
			task = m_tasks.front();
			m_tasks.pop();
		}
		
		task();
	}
}

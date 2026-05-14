#ifndef THREADPOOL_H
#define THREADPOOL_H

#include <iostream>
#include <queue>
#include <mutex>
#include <condition_variable>
#include <thread>
#include <chrono>
#include <functional>
#include <vector>


class ThreadPool
{
public:
	ThreadPool(int thnum):m_done(false)
	{
		for(int i = 0; i < thnum; i++)
		{
			/*emplace_back直接在容器末尾构造线程对象，避免拷贝
			[this]捕获当前对象的指针，这样lambda内部就可以调用成员函数*/
			m_vec.emplace_back([this]
			{
				this->workerLoop();//调用私有成员变量
			});
		}
	}
	
	//禁止拷贝
	ThreadPool(const ThreadPool&) = delete;
	ThreadPool& operator=(const ThreadPool&) = delete;
	
	
	~ThreadPool()
	{
		{
			std::unique_lock<std::mutex> lock(m_mux);
			m_done = true;
		}
		m_cv.notify_all();
		for(std::thread& worker : m_vec)
		{
			if(worker.joinable())
			{
				worker.join();
			}
		}
	}
	template<class F>
	void enqueue(F&& f)
	{
		{
			std::unique_lock<std::mutex>lock(m_mux);
			m_tasks.emplace(std::forward<F>(f));
		}
		m_cv.notify_one();
	}
private:
	std::vector<std::thread> m_vec;
	std::mutex m_mux;
	std::queue<std::function<void()>>m_tasks;
	std::condition_variable m_cv;
	bool m_done;
	void workerLoop();
};

#endif

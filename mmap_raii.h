#ifndef	MMAP_RAII_H
#define	MMAP_RAII_H

#include <iostream>
#include <unistd.h>
#include <stdexcept>
#include <utility>
#include <sys/mman.h>

class Mmap
{	
public:
	//构造函数：执行mmap
	//参数与mmap系统调用一致，但addr通常传nullptr,所以这里默认nullptr
	explicit Mmap(size_t length,int prot = PROT_READ,int flags = MAP_PRIVATE,int fd = -1,off_t offset = 0,void* addr = nullptr):m_addr(nullptr),m_length(length)
	{
		//mmap不允许长度为0
		if(length == 0)
		{
			throw std::runtime_error("mmap:length cannot be zero");
		}
		//调用mmap
		void *mapped = mmap(addr,length,prot,flags,fd,offset);
		if(mapped == MAP_FAILED)
		{
			throw std::runtime_error("mmap failed");
		}
		//将映射区的起始虚拟地址保存到m_addr
		m_addr = static_cast<char*>(mapped);
	}
	//析构函数：自动释放映射
	~Mmap()
	{
		reset();	//调用reset释放资源
	}	
	//禁止拷贝构造（拷贝构造函数被删除）
	Mmap(const Mmap&) = delete;
	//禁止拷贝赋值（拷贝赋值运算符被删除）
	Mmap& operator=(const Mmap&) = delete;
	
	//移动构造函数：将other的资源转移给当前对象
	//noexcept表示此函数不会抛出异常，用于优化(如vector扩容时优先移动)
	Mmap(Mmap&& other)noexcept
	:m_addr(std::exchange(other.m_addr,nullptr)),
	m_length(std::exchange(other.m_length,0)){}
	
	//移动赋值运算符
	Mmap& operator=(Mmap&& other)noexcept{
		if(this != &other)	//防止自赋值
		{
			reset();//先释放当前对象资源
			m_addr = std::exchange(other.m_addr,nullptr);
			m_length = std::exchange(other.m_length,0);
		}
		return *this;
	}
	
	//获取映射数据指针
	char* Addr()const noexcept
	{
		return m_addr;
	}
	
	//获取映射大小
	size_t Length()const noexcept
	{
		return m_length;
	}
	
	//检查映射是否有效
	bool valid()const noexcept
	{
		return m_addr != nullptr;
	}
	
	//允许将对象直接用于布尔上下文，例如if(mapped){...}
	explicit operator bool() const noexcept
	{
		return valid();
	}
	
	//显式释放映射（可提前调用）
	void reset()
	{
		if(m_addr)
		{
			munmap(m_addr,m_length);
			m_addr = nullptr;
			m_length = 0;
		}
	}
	
	//释放所有权（返回指针，之后不再管理，需用户手动munmap）
	void* release() noexcept
	{
		void* p = m_addr;
		m_addr = nullptr;
		m_length = 0;
		return p;
	}
	
private:
	char* m_addr;	//映射的起始地址
	size_t m_length;	//映射的长度
};

#endif //MMAP_RAII_H

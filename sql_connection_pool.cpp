#include "sql_connection_pool.h"

connection_pool::connection_pool()
{
	m_CurConn = 0;
	m_FreeConn = 0;
}

//获取单例
connection_pool *connection_pool::GetInstance()
{
	static connection_pool connPool;
	return &connPool;
}

//初始化连接池
void connection_pool::init(string url,string User,string PassWord,string DBName,int Port,int MaxConn)
{
	m_url = url;
	m_User = User;
	m_PassWord = PassWord;
	m_DatabaseName = DBName;
	
	for(int i = 0; i < MaxConn; i++)
	{
		MYSQL *con = NULL;
		con = mysql_init(con);
		
		if(con == NULL)
		{
			fprintf(stderr,"MySQL Error\n");
			exit(1);
		}
		
		con = mysql_real_connect(con,url.c_str(),User.c_str(),PassWord.c_str(),DBName.c_str(),Port,NULL,0);
		
		if(con == NULL)
		{
			fprintf(stderr,"MySQL Connect Error\n");
			exit(1);
		}
		connList.push_back(con);
		++m_FreeConn;
	}
	
	//初始化信号量，初始值为最大连接数
	sem_init(&reserve,0,m_FreeConn);
	m_MaxConn = m_FreeConn;
}

//当有请求时，从连接池中返回一个可用连接，更新已用和空闲连接数
MYSQL *connection_pool::GetConnection()
{
	MYSQL *con = NULL;
	
	if(0 == connList.size())return NULL;
	
	//信号量等待：如果没有连接可用，线程会阻塞在这里
	sem_wait(&reserve);
	
	m_lock.lock();
	con = connList.front();
	connList.pop_front();
	
	--m_FreeConn;
	++m_CurConn;
	
	m_lock.unlock();
	return con;
}

//释放连接放回池子
//释放当前使用的连接
bool connection_pool::ReleaseConnection(MYSQL *con)
{
	if(NULL == con)return false;
	
	m_lock.lock();
	connList.push_back(con);
	++m_FreeConn;
	--m_CurConn;
	m_lock.unlock();
	
	//信号量释放，提醒有新连接可用
	sem_post(&reserve);
	return true;
}

//销毁池子
void connection_pool::DestroyPool()
{
	m_lock.lock();
	if(connList.size() > 0)
	{
		for(auto it = connList.begin(); it != connList.end(); ++it)
		{
			MYSQL *con = *it;
			mysql_close(con);
		}
		m_CurConn = 0;
		m_FreeConn = 0;
		connList.clear();
	}
	m_lock.unlock();
}

connection_pool::~connection_pool()
{
	DestroyPool();
}

//RAII具体实现
connectionRAII::connectionRAII(MYSQL **con,connection_pool *connPool)
{
	*con = connPool->GetConnection();
	conRAII = *con;
	poolRAII = connPool;//不加这一行析构时找不到池子
}

connectionRAII::~connectionRAII()
{
	poolRAII->ReleaseConnection(conRAII);
}

#ifndef SQL_CONNECTION_POOL_H
#define SQL_CONNECTION_POOL_H

#include <stdio.h>
#include <list>
#include <mysql/mysql.h>
#include <string>
#include <iostream>
#include <mutex>
#include <semaphore.h>

using namespace std;

class connection_pool
{
public:
	//获取单例
	static connection_pool *GetInstance();
	
	//初始化连接池
	void init(string url,string User,string PassWord,string DBName,int Port,int MaxConn);
	
	//获取一个空闲连接
	MYSQL *GetConnection();
	
	//释放连接放回池子
	bool ReleaseConnection(MYSQL *conn);
	
	//销毁池子
	void DestroyPool();
	
private:
	connection_pool();
	~connection_pool();
	
	int m_MaxConn;//最大连接数
	int m_CurConn;//当前已使用的连接数
	int m_FreeConn;//当前空闲的连接数
	
	mutex m_lock;//互斥锁保护list
	list<MYSQL*> connList;//连接池
	sem_t reserve;//信号量：记录池中空闲连接数
	
public:
	string m_url;//数据库地址
	string m_Port;//数据库端口
	string m_User;//登陆数据库用户名
	string m_PassWord;//登陆数据库密码
	string m_DatabaseName;//使用数据库名
};

//RAII机制：自动获取和释放连接
class connectionRAII
{
public:
	//构造函数即“取货”
	connectionRAII(MYSQL **con,connection_pool *connPool);
	//析构函数即“还货”
	~connectionRAII();
	
private:
	MYSQL *conRAII;
	connection_pool *poolRAII;
};

#endif

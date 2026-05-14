#include "lst_timer.h"
#include <stdio.h>

sort_timer_lst::~sort_timer_lst()
{
	util_timer *tmp = head;
	while(tmp)
	{
		head = tmp->next;
		delete tmp;
		tmp = head;
	}
}

//添加定时器
void sort_timer_lst::add_timer(util_timer *timer)
{
	if(!timer)return;
	if(!head)
	{
		head = tail = timer;
		return;
	}
	//如果新的定时器超时时间比链表头还小，就把它当成新的头部
	if(timer->expire < (head->expire))
	{
		timer->next = head;
		head->prev = timer;
		head = timer;
		return;
	}
	//否则，调用私有函数插入到合适的位置
	add_timer(timer,head);
}

//当客户端有活跃时，延后它的超时时间，并调整它在链表里的位置
void sort_timer_lst::adjust_timer(util_timer *timer)
{
	if(!timer) return;
	util_timer *tmp = timer->next;
	//如果被调整的目标原来在尾部，或者调整后依然小于它下一个节点的超时时间，则不需要调整
	if(!tmp || (timer->expire < tmp->expire))
	{
		return;
	}
	//把它从链表里取出来，重新插入
	if(timer == head)
	{
		head = head->next;
		head->prev = NULL;
		timer->next = NULL;
		add_timer(timer,head);
	}
	else
	{
		timer->prev->next = timer->next;
		timer->next->prev = timer->prev;
		add_timer(timer,timer->next);
	}
}

//删除定时器
void sort_timer_lst::del_timer(util_timer *timer)
{
	if(!timer)return;
	if((timer == head) && (timer == tail))
	{
		delete timer;
		head = NULL;
		tail = NULL;
		return;
	}
	if(timer == head)
	{
		head = head->next;
		head->prev = NULL;
		delete timer;
		return;
	}
	if(timer == tail)
	{
		tail = tail->next;
		tail->next = NULL;
		delete timer;
		return;
	}
	timer->prev->next = timer->next;
	timer->next->prev = timer->prev;
	delete timer;
}

//心跳函数：服务器每次心跳都会调用它，检查并清理过期的定时器
void sort_timer_lst::tick()
{
	if(!head)return;
	
	//获取当前时间
	time_t cur = time(NULL);
	util_timer *tmp = head;
	
	//从头遍历，因为是升序的，只要碰到一个没超时的，后面的肯定都没超时
	while(tmp)
	{
		if(cur < tmp->expire)
		{
			break;//还没到时间
		}
		
		//执行回调函数（比如关闭连接，清理资源）
		tmp->cb_func(tmp->user_data);
		
		//从链表中删掉它
		head = tmp->next;
		if(head)head->prev = NULL;
		delete tmp;
		tmp = head;
	}
}

void sort_timer_lst::add_timer(util_timer *timer,util_timer *lst_head)
{
	util_timer *prev = lst_head;
	util_timer *tmp = prev->next;
	while(tmp)
	{
		if(timer->expire < (tmp->expire))
		{
			prev->next = timer;
			timer->next = tmp;
			tmp->prev = timer;
			timer->prev = prev;
			break;
		}
		prev = tmp;
		tmp = tmp->next;
	}
	if(!tmp)
	{
		prev->next = timer;
		timer->prev = prev;
		timer->next = NULL;
		tail = timer;
	}
}

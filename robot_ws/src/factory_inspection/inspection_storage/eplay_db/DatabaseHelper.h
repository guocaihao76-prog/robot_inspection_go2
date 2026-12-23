#pragma once
#include"public.h"
#include<map>
#include<list>
#include<memory>
#include<vector>
//表结构
class _Table_ ;
using PTable = std::shared_ptr<_Table_>;
using KeyValue = std::map<Buffer, Buffer>;
using Result = std::list<PTable>;

class CDatabaseClient
{
public:
	CDatabaseClient() {}
	CDatabaseClient(const CDatabaseClient&) = delete;
	CDatabaseClient& operator=(const CDatabaseClient&) = delete;
	virtual ~CDatabaseClient(){}
public:
	//sqlite3是本地连接，mysql是网络连接
	virtual int Connect(const KeyValue& args) = 0;
	virtual int Exec(const Buffer& sql) = 0;
	//带结果的执行：查询语句，结果，结果生成的表结构
	virtual int Exec(const Buffer& sql, Result& result, const _Table_& table) = 0;
	//开启事务
	virtual int StartTransaction() = 0;
	//提交事务
	virtual int CommitTransaction() = 0;
	//回滚事务
	virtual int RollbackTransaction() = 0;
	//是否连接
	virtual bool IsConnected() = 0;
	virtual int Close() = 0;
};
class _Field_;
using PField = std::shared_ptr<_Field_>;
using FieldArray = std::vector< PField>;
using FieldMap = std::map<Buffer, PField>;
//表和列的基类
class _Table_ {
public:
	_Table_() : isUsed(false) {}
	virtual ~_Table_(){}
	//返回创建的sql语句.创建、删除
	virtual Buffer Create() = 0;
	virtual Buffer Drop() = 0;
	//增删改查
	virtual Buffer Insert(const _Table_& values) = 0;
	virtual Buffer Delete(const Buffer& condition = "") = 0;
	virtual Buffer Modify(const _Table_& values) = 0;//更新TODO:参数优化
	virtual Buffer Query() = 0;
	//复制，创建一个基于表的对象，给查询用。公布一个接口，根据不同的表类型来接收sqlite、mysql
	virtual PTable Copy() const= 0;
	virtual void ClearFieldUsed() = 0;
public:
	//工具：获取表的全名
	virtual operator const Buffer() const = 0;
public:
	//表所属的DataBase名称，有很多数据库 
	// 每一个database有若干张表，每一个table有很多列，每一个列里面有很多记录，10w条以上sqlite要换成mysql
	Buffer Database;
	Buffer Name;
	FieldArray FieldDefine; //列的定义，用来查询结果  有序持有的结果
	FieldMap Fields;//列的定义映射表   keyvakue，给定可以快速查询结果
public:
	bool isUsed;
};

enum {
	SQL_INSERT =1,//插入的列
	SQL_MODIFY=2,//修改的列
	SQL_CONDITION=4  //查询条件的列
};

class _Field_ {
public:
	_Field_() : Attr(0), Condition(0) {}
	_Field_(const _Field_& field);
	virtual _Field_& operator=(const _Field_& field);
	virtual ~_Field_() {}
public:
	virtual Buffer Create() = 0;
	virtual PField Copy() const = 0;
	virtual void LoadNull() = 0;
	virtual void LoadFromStr(const Buffer& str) = 0;  //字符串加载值
	//where语句使用的
	virtual Buffer toEqualExp() = 0;   //条件：等于号的表达式
	virtual Buffer toSqlStr() = 0;  //列变成字符串的
	virtual operator const Buffer() const = 0;  //列的全名
public:
	Buffer Name;
	Buffer Type;
	Buffer Size;
	unsigned Attr;
	Buffer Default;
	Buffer Check;
	//操作条件
	unsigned Condition;
};
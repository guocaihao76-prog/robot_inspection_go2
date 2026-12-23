#pragma once
#include"public.h"
#include"DatabaseHelper.h"
#include <sqlite3.h>
class Sqlite3Client:public CDatabaseClient
{
public:
	Sqlite3Client() { m_db = NULL, m_stmt = NULL; }
	Sqlite3Client(const Sqlite3Client&) = delete;
	Sqlite3Client& operator=(const Sqlite3Client&) = delete;
	virtual ~Sqlite3Client();
public:
	//sqlite3是本地连接，mysql是网络连接
	virtual int Connect(const KeyValue& args) override;
	virtual int Exec(const Buffer& sql) override;
	//带结果的执行：查询语句，结果，结果生成的表结构
	virtual int Exec(const Buffer& sql, Result& result, const _Table_& table) override;
	//开启事务
	virtual int StartTransaction() override;
	//提交事务
	virtual int CommitTransaction() override;
	//回滚事务
	virtual int RollbackTransaction() override;
	virtual int Close() override;

    // The caller owns the statement and must finalize it before closing.
    int Prepare(const char* sql, sqlite3_stmt** statement);
	//是否连接  true表示连接中  false表示未连接
	virtual bool IsConnected() override;
private:
	static int ExecCallback(void* arg, int count, char** values, char** names);
	int ExecCallback(Result& result,const _Table_& table,int count, char** names, char** values);
private:
	sqlite3_stmt* m_stmt;//做处理
	sqlite3* m_db;
private:
	class ExecParam {
	public:
		ExecParam(Sqlite3Client* obj, Result& result, const _Table_& table) 
			:obj(obj),result(result),table(table)
		{}
		Sqlite3Client* obj;
		Result& result;
		const _Table_& table;
	};
};

enum SqlType{
	TYPE_NULL=0,
	TYPE_BOOL = 1,
	TYPE_INT = 2,
	TYPE_DATETIME = 4,
	TYPE_REAL = 8,
	TYPE_VARCHAR = 16,
	TYPE_TEXT = 32,
	TYPE_BLOB = 64
};

enum {
	NOT_NULL = 1,
	DEFAULT = 2,
	UNIQUE = 4,
	PRIMARY_KEY = 8,
	CHECK = 16,
	AUTOINCREMENT = 32
};

class _sqlite3_table_ :public _Table_
{
public:
	_sqlite3_table_():_Table_() {}
	_sqlite3_table_(const _sqlite3_table_& table);
	_sqlite3_table_& operator=(const _sqlite3_table_& table);
	virtual ~_sqlite3_table_() {}
	//返回创建的sql语句.创建、删除
	virtual Buffer Create() override;
	virtual Buffer Drop() override;
	//增删改查
	virtual Buffer Insert(const _Table_& values) override;
	virtual Buffer Delete(const Buffer& condition="") override;
	virtual Buffer Modify(const _Table_& values) override;//更新TODO:参数优化
	virtual Buffer Query() override;
	//复制，创建一个基于表的对象，给查询用。公布一个接口，根据不同的表类型来接收sqlite、mysql
	virtual PTable Copy() const override;
	virtual void ClearFieldUsed() override;
public:
	//工具：获取表的全名
	virtual operator const Buffer() const override;
public:
	//表所属的DataBase名称，有很多数据库 
	// 每一个database有若干张表，每一个table有很多列，每一个列里面有很多记录，10w条以上sqlite要换成mysql
	/* 继承 _Table_ 的 Buffer Database;，不重复声明 */ 
	/* 继承 _Table_ 的 Buffer Name;，不重复声明 */ 
	/* 继承 _Table_ 的 FieldArray FieldDefine;，不重复声明 */  //列的定义，用来查询结果  有序持有的结果
	/* 继承 _Table_ 的 FieldMap Fields;，不重复声明 */ //列的定义映射表   keyvakue，给定可以快速查询结果
};

class _sqlite3_field_ :public _Field_
{
public:
	_sqlite3_field_(int ntype, const Buffer& name, unsigned attr, const Buffer& type, const Buffer& size,
		const Buffer& default_, const Buffer& check);
	explicit _sqlite3_field_(SqlType type = TYPE_TEXT);
	virtual Buffer Create() override;
	virtual Buffer Drop(const _Table_& table);
	//增删改查
	virtual Buffer Insert(const _Table_& table);
	virtual Buffer Delete(const _Table_& table);
	virtual Buffer Modify(const _Table_& table, const Buffer& newName);//更新TODO:参数优化
	virtual Buffer Query(const _Table_& table);
	//复制，创建一个基于表的对象，给查询用。公布一个接口，根据不同的表类型来接收sqlite、mysql
	virtual PField Copy() const override;
	// 字段复制返回字段指针；上方原批注中的表复制含义适用于 _Table_。
	void LoadFromStr(const Buffer& str) override;
	void LoadNull() override;
	Buffer toEqualExp() override;
	Buffer toSqlStr() override;
	operator const Buffer() const override;
	bool IsNull() const { return isNull; }
private:
	SqlType EffectiveType() const;
	// Buffer 是非平凡类型，普通结构避免 union 活跃成员的手动生命周期管理。
	struct FieldValue {
		FieldValue() : Bool(false), Integer(0), Double(0.0) {}
		bool Bool;
		sqlite3_int64 Integer;
		double Double;
		Buffer String;
	}Value;
	SqlType ntype;
	bool isNull;
};

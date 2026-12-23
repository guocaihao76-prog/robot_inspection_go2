#include "Sqlite3Client.h"
#include <cstdio>
#include <stdexcept>
#include <utility>
#include <limits>
#include <sstream>
#include <iomanip>
#include <locale>
#include <cmath>

namespace {
// Identifiers use double quotes; values use single quotes. Double an embedded quote.
Buffer Quote(const Buffer& text, char delimiter)
{
    if (text.find('\0') != Buffer::npos)
        throw std::invalid_argument("SQL text cannot contain an embedded NUL");
    Buffer result;
    result += delimiter;
    for (char ch : text) {
        result += ch;
        if (ch == delimiter) result += ch;
    }
    result += delimiter;
    return result;
}

Buffer ColumnName(const Buffer& name)
{
    if (name.empty()) throw std::invalid_argument("Empty column name");
    return Quote(name, '"');
}

void RequireColumn(const _Table_& table, const PField& field)
{
    if (!field) throw std::invalid_argument("Null field");
    for (const auto& definition : table.FieldDefine) {
        if (definition && definition->Name == field->Name) return;
    }
    throw std::invalid_argument("Unknown column: " + field->Name);
}

Buffer Conditions(const _Table_& target, const _Table_& values)
{
    Buffer condition;
    for (const auto& field : values.FieldDefine) {
        if (!field) throw std::invalid_argument("Null field");
        if (!(field->Condition & SQL_CONDITION)) continue;
        RequireColumn(target, field);
        if (!condition.empty()) condition += " AND ";
        condition += field->toEqualExp();
    }
    return condition;
}
}

Sqlite3Client::~Sqlite3Client()
{
    if (m_db) sqlite3_close_v2(m_db);
}

int Sqlite3Client::Connect(const KeyValue& args)
{
    //不能反复连
    auto it = args.find("host"); // For SQLite, host is a database filename or :memory:.
    if (it == args.end() || it->second.empty()) return -1;
    if (m_db) return -2;
    int ret = sqlite3_open(it->second.c_str(), &m_db);
    if (ret != SQLITE_OK) {
        std::fprintf(stderr, "SQLite open failed (%d)\n", ret);
        if (m_db) sqlite3_close(m_db);
        m_db = nullptr;
        return -3;
    }
    return 0;
}

int Sqlite3Client::Exec(const Buffer& sql)
{
    if (!m_db || sql.empty()) return -1;
    int ret = sqlite3_exec(m_db, sql.c_str(), nullptr, nullptr, nullptr);
    if (ret != SQLITE_OK) {
        std::fprintf(stderr, "SQLite execution failed (%d)\n", ret);
        return -2;
    }
    return 0;
}

int Sqlite3Client::Exec(const Buffer& sql, Result& result, const _Table_& table)
{
    if (!m_db || sql.empty()) return -1;
    char* errmsg = nullptr;
    Result rows; // Append only when the entire query succeeds.
    ExecParam param(this, rows, table);
    int ret = sqlite3_exec(m_db, sql.c_str(), &Sqlite3Client::ExecCallback, &param, &errmsg);
    if (ret != SQLITE_OK)
        std::fprintf(stderr, "SQLite query failed (%d)\n", ret);
    sqlite3_free(errmsg);
    if (ret != SQLITE_OK) return -2;
    result.splice(result.end(), rows);
    return 0;
}

int Sqlite3Client::StartTransaction() { return Exec("BEGIN TRANSACTION;"); }
int Sqlite3Client::CommitTransaction() { return Exec("COMMIT;"); }
int Sqlite3Client::RollbackTransaction() { return Exec("ROLLBACK;"); }

int Sqlite3Client::Close()
{
    if (!m_db) return 0;
    int ret = sqlite3_close(m_db);
    if (ret != SQLITE_OK) {
        std::fprintf(stderr, "SQLite close failed (%d)\n", ret);
        return -2;
    }
    m_db = nullptr;
    return 0;
}

bool Sqlite3Client::IsConnected() { return m_db != nullptr; }

int Sqlite3Client::Prepare(const char* sql, sqlite3_stmt** statement)
{
    if (!statement) return SQLITE_MISUSE;
    *statement = nullptr;
    if (!m_db || !sql) return SQLITE_MISUSE;
    return sqlite3_prepare_v2(m_db, sql, -1, statement, nullptr);
}

int Sqlite3Client::ExecCallback(void* arg, int count, char** values, char** names)
{
    auto* param = static_cast<ExecParam*>(arg);
    if (!param || !param->obj) return -1;
    // Exceptions must not escape through SQLite's C callback boundary.
    try {
        return param->obj->ExecCallback(param->result, param->table, count, names, values);
    } catch (...) {
        return -1;
    }
}

int Sqlite3Client::ExecCallback(Result& result, const _Table_& table,
                               int count, char** names, char** values)
{
    //这样调用要在那边加const
    PTable row = table.Copy();
    if (!row) return -1;
    // A partial SELECT must not retain unselected values from the template.
    for (const auto& field : row->FieldDefine) {
        if (!field) return -1;
        field->LoadNull();
        field->Condition = 0;
    }
    for (int i = 0; i < count; ++i) {
        if (!names[i]) return -1;
        auto it = row->Fields.find(names[i]);
        if (it == row->Fields.end() || !it->second) {
            std::fputs("SQLite returned an unexpected result column\n", stderr);
            return -2;
        }
        if (values[i]) it->second->LoadFromStr(values[i]);
        else it->second->LoadNull();
    }
    result.push_back(row);
    return 0;
}

_sqlite3_table_::_sqlite3_table_(const _sqlite3_table_& table)
{
    Database = table.Database;
    Name = table.Name;
    isUsed = table.isUsed;
    for (const auto& source : table.FieldDefine) {
        if (!source) throw std::invalid_argument("Null field");
        PField field = source->Copy();
        if (!field || field->Name.empty() || Fields.count(field->Name))
            throw std::invalid_argument("Invalid or duplicate column");
        FieldDefine.push_back(field);
        Fields[field->Name] = field;
    }
}

_sqlite3_table_& _sqlite3_table_::operator=(const _sqlite3_table_& table)
{
    if (this != &table) {
        _sqlite3_table_ copy(table);
        Database.swap(copy.Database);
        Name.swap(copy.Name);
        FieldDefine.swap(copy.FieldDefine);
        Fields.swap(copy.Fields);
        std::swap(isUsed, copy.isUsed);
    }
    return *this;
}

Buffer _sqlite3_table_::Create()
{
    //CREATE TABLE IF NOT EXISTS 表全名（列定义）
    // 表全名=数据库，表名
    //我们要做的是拼接sql语句
    if (FieldDefine.empty()) throw std::invalid_argument("Table has no columns");
    Buffer sql = "CREATE TABLE IF NOT EXISTS " + (Buffer)*this + " (\n";
    for (size_t i = 0; i < FieldDefine.size(); ++i) {
        if (!FieldDefine[i]) throw std::invalid_argument("Null field");
        if (i) sql += ",\n";
        sql += FieldDefine[i]->Create();
    }
    sql += "\n);";
    return sql;
}

Buffer _sqlite3_table_::Drop()
{
    return "DROP TABLE IF EXISTS " + (Buffer)*this + ";";
}

Buffer _sqlite3_table_::Insert(const _Table_& values)
{
    //插入是给很多列，给列的值，有些列没有值，要搞清楚哪些列要值，哪些不需要。
    //INSERT INTO 表全名（列1，。。。列n）
    //VALUES(值1，。。值n)
    Buffer columns, literals;
    for (const auto& field : values.FieldDefine) {
        if (!field) throw std::invalid_argument("Null field");
        if (!(field->Condition & SQL_INSERT)) continue;
        RequireColumn(*this, field);
        if (!columns.empty()) { columns += ", "; literals += ", "; }
        columns += ColumnName(field->Name);
        literals += field->toSqlStr();
    }
    Buffer sql = "INSERT INTO " + (Buffer)*this;
    if (columns.empty()) return sql + " DEFAULT VALUES;";
    return sql + " (" + columns + ") VALUES (" + literals + ");";
}

Buffer _sqlite3_table_::Delete(const Buffer& condition)
{
    //删除要带条件 DELETE FROM 表全名 WHERE 条件
    // An explicit condition is trusted SQL. Empty conditions delete every row.
    Buffer where = condition.empty() ? Conditions(*this, *this) : condition;
    Buffer sql = "DELETE FROM " + (Buffer)*this;
    if (!where.empty()) sql += " WHERE " + where;
    return sql + ";";
}

Buffer _sqlite3_table_::Modify(const _Table_& values)
{
    Buffer assignments;
    for (const auto& field : values.FieldDefine) {
        if (!field) throw std::invalid_argument("Null field");
        if (!(field->Condition & SQL_MODIFY)) continue;
        RequireColumn(*this, field);
        if (!assignments.empty()) assignments += ", ";
        assignments += ColumnName(field->Name) + " = " + field->toSqlStr();
    }
    if (assignments.empty()) throw std::invalid_argument("No SQL_MODIFY fields");
    Buffer where = Conditions(*this, values);
    if (where.empty()) throw std::invalid_argument("UPDATE requires SQL_CONDITION fields");
    return "UPDATE " + (Buffer)*this + " SET " + assignments + " WHERE " + where + ";";
}

Buffer _sqlite3_table_::Query()
{
    //查询
    //SELECT 列名1，列名2.。。。  FROM 表全名；
    //FieldDefine列的定义，例如本列是age、int类型
    if (FieldDefine.empty()) throw std::invalid_argument("Table has no columns");
    Buffer sql = "SELECT ";
    for (size_t i = 0; i < FieldDefine.size(); ++i) {
        if (!FieldDefine[i]) throw std::invalid_argument("Null field");
        if (i) sql += ", ";
        sql += ColumnName(FieldDefine[i]->Name);
    }
    sql += " FROM " + (Buffer)*this;
    Buffer where = Conditions(*this, *this);
    if (!where.empty()) sql += " WHERE " + where;
    return sql + ";";
}

PTable _sqlite3_table_::Copy() const
{
    return std::make_shared<_sqlite3_table_>(*this);
}

void _sqlite3_table_::ClearFieldUsed()
{
    for (const auto& field : FieldDefine) {
        if (field) field->Condition = 0;
    }
    isUsed = false;
}

_sqlite3_table_::operator const Buffer() const
{
    if (Name.empty()) throw std::invalid_argument("Empty table name");
    Buffer fullName;
    if (!Database.empty()) fullName = Quote(Database, '"') + ".";
    fullName += Quote(Name, '"');
    return fullName;
}


_sqlite3_field_::_sqlite3_field_(int ntype,const Buffer& name,unsigned attr,const Buffer& type,const Buffer& size,
    const Buffer& default_,const Buffer& check)
    : ntype(static_cast<SqlType>(ntype)), isNull(true)
{
    Name = name;
    Attr = attr;
    Type = type;
    Size = size;
    Default = default_;
    Check = check;
}

_sqlite3_field_::_sqlite3_field_(SqlType type) : ntype(type), isNull(true)
{
    switch (type) {
    case TYPE_NULL: Type = "TEXT"; break;
    case TYPE_BOOL: Type = "BOOLEAN"; break;
    case TYPE_INT: Type = "INTEGER"; break;
    case TYPE_DATETIME: Type = "DATETIME"; break;
    case TYPE_REAL: Type = "REAL"; break;
    case TYPE_VARCHAR: Type = "VARCHAR"; break;
    case TYPE_TEXT: Type = "TEXT"; break;
    case TYPE_BLOB: Type = "BLOB"; break;
    default: throw std::invalid_argument("Unknown SqlType");
    }
}

SqlType _sqlite3_field_::EffectiveType() const
{
    // Type 是公共的列类型定义；按它识别值，避免修改 Type 后仍使用过期标签。
    if (Type.empty()) return ntype;
    if (!sqlite3_stricmp(Type.c_str(), "INTEGER") || !sqlite3_stricmp(Type.c_str(), "INT")) return TYPE_INT;
    if (!sqlite3_stricmp(Type.c_str(), "BOOLEAN") || !sqlite3_stricmp(Type.c_str(), "BOOL")) return TYPE_BOOL;
    if (!sqlite3_stricmp(Type.c_str(), "REAL") || !sqlite3_stricmp(Type.c_str(), "DOUBLE") || !sqlite3_stricmp(Type.c_str(), "FLOAT")) return TYPE_REAL;
    if (!sqlite3_stricmp(Type.c_str(), "BLOB")) return TYPE_BLOB;
    return TYPE_TEXT; // TEXT/VARCHAR/DATETIME 等按字符串表示。
}

Buffer _sqlite3_field_::Create()
{
    //"名称  类型  属性
    // Create 返回列定义片段，供 CREATE TABLE 或 ADD COLUMN 使用。
    if (Type.empty()) throw std::invalid_argument("Empty column type");
    Buffer sql = ColumnName(Name) + " " + Type;
    if (!Size.empty()) sql += "(" + Size + ")";
    if (Attr & PRIMARY_KEY) sql += " PRIMARY KEY";
    if (Attr & AUTOINCREMENT) {
        if (!(Attr & PRIMARY_KEY) || sqlite3_stricmp(Type.c_str(), "INTEGER") || !Size.empty())
            throw std::invalid_argument("AUTOINCREMENT requires INTEGER PRIMARY KEY");
        sql += " AUTOINCREMENT";
    }
    if (Attr & NOT_NULL) sql += " NOT NULL";
    if (Attr & UNIQUE) sql += " UNIQUE";
    if (Attr & DEFAULT) {
        if (Default.empty()) throw std::invalid_argument("DEFAULT expression is empty");
        sql += " DEFAULT " + Default;
    }
    if (Attr & CHECK) {
        if (Check.empty()) throw std::invalid_argument("CHECK expression is empty");
        sql += " CHECK (" + Check + ")";
    }
    return sql;
}

Buffer _sqlite3_field_::Insert(const _Table_& table)
{
    // 列的增加改变表结构，而不是 INSERT INTO 增加一条记录。
    if (Attr & (PRIMARY_KEY | UNIQUE | AUTOINCREMENT))
        throw std::invalid_argument("ADD COLUMN cannot add PRIMARY KEY, UNIQUE or AUTOINCREMENT");
    Buffer literal = Default;
    const size_t first = literal.find_first_not_of(" \t\r\n");
    if (first == Buffer::npos) literal.clear();
    else literal = literal.substr(first, literal.find_last_not_of(" \t\r\n") - first + 1);
    if ((Attr & NOT_NULL) && (!(Attr & DEFAULT) || literal.empty() || !sqlite3_stricmp(literal.c_str(), "NULL")))
        throw std::invalid_argument("ADD COLUMN NOT NULL requires a non-NULL default");
    if (Attr & DEFAULT) {
        if ((!literal.empty() && literal[0] == '(') || !sqlite3_stricmp(literal.c_str(), "CURRENT_TIME") ||
            !sqlite3_stricmp(literal.c_str(), "CURRENT_DATE") || !sqlite3_stricmp(literal.c_str(), "CURRENT_TIMESTAMP"))
            throw std::invalid_argument("ADD COLUMN requires a constant default");
    }
    return "ALTER TABLE " + (Buffer)table + " ADD COLUMN " + Create() + ";";
}

Buffer _sqlite3_field_::Drop(const _Table_& table)
{
    // 仅生成语句，不删除数据库文件或数据；旧版本不偷偷用不完整元数据重建表。
    if (sqlite3_libversion_number() < 3035000)
        throw std::runtime_error("DROP COLUMN requires SQLite >= 3.35.0; current SQLite needs a reviewed table rebuild migration");
    if (Attr & (PRIMARY_KEY | UNIQUE))
        throw std::invalid_argument("Cannot DROP a PRIMARY KEY or UNIQUE column");
    return "ALTER TABLE " + (Buffer)table + " DROP COLUMN " + ColumnName(Name) + ";";
}

Buffer _sqlite3_field_::Delete(const _Table_& table)
{
    return Drop(table); // 列删除与表的 DELETE FROM（删除记录）含义不同。
}

Buffer _sqlite3_field_::Modify(const _Table_& table, const Buffer& newName)
{
    // 当前实现只改列名；SQLite 3.31.1 改类型/约束需经过表重建迁移。
    if (sqlite3_libversion_number() < 3025000)
        throw std::runtime_error("RENAME COLUMN requires SQLite >= 3.25.0");
    return "ALTER TABLE " + (Buffer)table + " RENAME COLUMN " + ColumnName(Name) +
           " TO " + ColumnName(newName) + ";";
}

Buffer _sqlite3_field_::Query(const _Table_& table)
{
    // 查询列结构，不是查询这一列的业务数据；结果列为 cid/name/type/notnull/dflt_value/pk。
    Buffer schema = table.Database.empty() ? Buffer("main") : table.Database;
    if (table.Name.empty()) throw std::invalid_argument("Empty table name");
    return "SELECT * FROM pragma_table_info(" + Quote(table.Name, '\'') + ", " + Quote(schema, '\'') +
           ") WHERE name = " + Quote(Name, '\'') + ";";
}

void _sqlite3_field_::LoadFromStr(const Buffer& str)
{
    // 先校验再提交值；转换失败时保留原值。
    switch (EffectiveType()) {
    case TYPE_NULL: LoadNull(); return;
    case TYPE_BOOL:
        if (str == "1" || !sqlite3_stricmp(str.c_str(), "true")) Value.Bool = true;
        else if (str == "0" || !sqlite3_stricmp(str.c_str(), "false")) Value.Bool = false;
        else throw std::invalid_argument("Invalid boolean value");
        break;
    case TYPE_INT: {
        size_t end = 0;
        long long value = std::stoll(str, &end);
        if (end != str.size())
            throw std::out_of_range("Invalid or out-of-range integer");
        Value.Integer = static_cast<sqlite3_int64>(value);
        break;
    }
    case TYPE_REAL: {
        std::istringstream input(str);
        input.imbue(std::locale::classic());
        double value;
        if (!(input >> value) || !std::isfinite(value)) throw std::invalid_argument("Invalid real value");
        input >> std::ws;
        if (!input.eof()) throw std::invalid_argument("Invalid real suffix");
        Value.Double = value;
        break;
    }
    case TYPE_BLOB:
        throw std::invalid_argument("BLOB values require bind_blob/column_blob; text callback is not binary-safe");
    default:
        Value.String = str;
        break;
    }
    // 同时保存原文本，避免外部调整 Type 后读取旧的数值成员。
    Value.String = str;
    isNull = false;
}

void _sqlite3_field_::LoadNull()
{
    Value.String.clear();
    Value.Bool = false;
    Value.Integer = 0;
    Value.Double = 0.0;
    isNull = true;
}

PField _sqlite3_field_::Copy() const
{
    return std::make_shared<_sqlite3_field_>(*this);
}

Buffer _sqlite3_field_::toEqualExp()
{
    if (isNull) return ColumnName(Name) + " IS NULL";
    return ColumnName(Name) + " = " + toSqlStr();
}

Buffer _sqlite3_field_::toSqlStr()
{
    if (isNull) return "NULL";
    // Type 允许由调用者修改，生成时重新验证，避免把非法文本当 SQL 数字拼入。
    _sqlite3_field_ checked(*this);
    checked.LoadFromStr(Value.String);
    switch (checked.EffectiveType()) {
    case TYPE_NULL: return "NULL";
    case TYPE_BOOL: return checked.Value.Bool ? "1" : "0";
    case TYPE_INT: return std::to_string(checked.Value.Integer);
    case TYPE_REAL: {
        std::ostringstream out;
        out.imbue(std::locale::classic());
        out << std::setprecision(std::numeric_limits<double>::max_digits10) << checked.Value.Double;
        return out.str();
    }
    default: return Quote(checked.Value.String, '\'');
    }
}

_sqlite3_field_::operator const Buffer() const
{
    return ColumnName(Name);
}

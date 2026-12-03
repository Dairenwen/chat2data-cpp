#include "dbSql.hpp"

#include "errorHandler.hpp"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <utility>

namespace chat2data
{
    std::string DBQueryUtils::QuoteColumns(const IDatabase &database, const std::vector<std::string> &names)
    {
        std::string result;
        for (const auto &name : names)
        {
            if (!result.empty())
                result += ", ";
            result += database.quoteIdentifier(name);
        }
        return result;
    }

    std::vector<std::string> DBQueryUtils::ColumnNames(const TableInfo &schema)
    {
        std::vector<std::string> names;
        names.reserve(schema.columns.size());
        for (const auto &column : schema.columns)
            names.push_back(column.name);
        return names;
    }

    std::uint64_t DBQueryUtils::ReadCount(const CellValue &value)
    {
        if (const auto *number = std::get_if<std::uint64_t>(&value))
            return *number;
        if (const auto *number = std::get_if<std::int64_t>(&value); number && *number >= 0)
            return static_cast<std::uint64_t>(*number);
        if (const auto *text = std::get_if<std::string>(&value))
        {
            std::uint64_t number;
            // std::from_chars 解析整数文本，确保整个字符串被解析且无错误
            const auto parsed = std::from_chars(text->data(), text->data() + text->size(), number);
            if (parsed.ec == std::errc{} && parsed.ptr == text->data() + text->size())
                return number;
        }
        throw Chat2DataException(ErrorCode::DB_QUERY_FAILED);
    }

    namespace
    {
        using Token = SQLValidator::Token;
        using Tokens = std::vector<Token>;

        [[noreturn]] void Reject()
        {
            throw Chat2DataException(ErrorCode::DB_SQL_REJECTED);
        }

        std::string_view Raw(std::string_view sql, const Token &token)
        {
            return sql.substr(token.offset, token.length);
        }

        // 将 SQL 中的表/列标识符解码为名称；拒绝当前方言不接受的引用形式和空名称。
        std::string Identifier(std::string_view raw, const Token &token, SQLDialect dialect)
        {
            if (token.kind == SQLValidator::Kind::Word && !Utils::IsAsciiDigit(raw.front()))
                return std::string(raw);
            if (token.kind != SQLValidator::Kind::Quoted ||
                (raw.front() != '`' && !(dialect == SQLDialect::SQLite && (raw.front() == '"' || raw.front() == '['))))
                Reject();
            std::string name;
            const auto quote = raw.back();
            raw = raw.substr(1, raw.size() - 2);
            for (std::size_t i = 0; i < raw.size(); ++i)
            {
                name += raw[i];
                if (raw[i] == quote && i + 1 < raw.size() && raw[i + 1] == quote)
                    ++i;
            }
            if (name.empty())
                Reject();
            return name;
        }

        // 只查找括号深度为零的 FROM，避免把表达式或嵌套片段里的关键字当成主表边界。
        std::size_t FindFrom(const Tokens &tokens)
        {
            int depth = 0;
            for (std::size_t i = 1; i < tokens.size(); ++i)
            {
                if (depth == 0 && tokens[i].is("from"))
                    return i;
                depth += tokens[i].is("(");
                depth -= tokens[i].is(")");
            }
            Reject();
        }
    }

    DBSql::DBSql(std::string_view sql, SQLDialect dialect) : _sql(sql), _dialect(dialect)
    {
        // 1. 按当前数据库方言分词；空语句、无法识别的语法或没有 token 都拒绝。tokenize 保留 token 在原文中的偏移，后续只改写表引用，不重建整条 SQL。
        if (!SQLValidator::tokenize(sql, dialect == SQLDialect::MySQL, _tokens).empty() || _tokens.empty())
            Reject();

        // 2. 根据首个命令确定操作类别，并定位本服务支持的唯一主表引用。
        const auto &command = _tokens.front();
        if (command.is("select"))
        {
            _kind = Kind::Select;
            // FindFrom 跳过括号内的子表达式，定位主查询的 FROM 表引用。
            _table_index = FindFrom(_tokens) + 1;
        }
        else if (dialect == SQLDialect::MySQL && (command.is("desc") || command.is("describe")))
        {
            _kind = Kind::Describe;
            _table_index = 1;
        }
        else if (dialect == SQLDialect::MySQL && command.is("show"))
        {
            _kind = Kind::Describe;
            // 获取 SHOW 语句的列/字段关键字位置
            const std::size_t column = _tokens.size() > 1 && _tokens[1].is("full") ? 2 : 1;
            // SHOW COLUMNS/FIELDS FROM table 语法要求严格，必须有 FROM/IN 关键字
            if (_tokens.size() != column + 3 || !(_tokens[column].is("columns") || _tokens[column].is("fields")) || !(_tokens[column + 1].is("from") || _tokens[column + 1].is("in")))
                Reject();
            _table_index = column + 2;
        }
        else if (command.is("insert") || command.is("replace") || command.is("delete") || command.is("update"))
        {
            _kind = Kind::Write;
            _table_index = command.is("update") ? 1 : 2;
            // INSERT/REPLACE/DELETE 语法要求严格，必须有 INTO/FROM 关键字；UPDATE 语法要求严格，必须有表名紧跟命令。
            if (_table_index == 2 && (_tokens.size() < 3 || !_tokens[1].is(command.is("delete") ? "from" : "into")))
                Reject();
        }
        else
            Reject();

        // 3. 做通用读写规则校验，并从原 SQL 中解析出目标表名供业务层鉴权。SQLValidator 检查危险语句和访问类别；Identifier 解码并限制表标识符的引用形式。
        if (_table_index >= _tokens.size() || !SQLValidator::Check(sql, dialect, _kind == Kind::Write ? SQLAccess::Write : SQLAccess::Read).empty())
            Reject();
        _table = Identifier(Raw(sql, _tokens[_table_index]), _tokens[_table_index], dialect);
    }

    class DBSqlParser
    {
    public:
        DBSqlParser(const DBSql &sql, const IDatabase &database, const TableInfo &visible, std::string_view actual)
            : _sql(sql), _database(database), _tokens(sql._tokens), _columns(DBQueryUtils::ColumnNames(visible)),
              _target(database.quoteIdentifier(actual))
        {
            // 先把经业务层授权的实际表名排入改写；后续 SELECT/写入分支再校验列并补充改写。
            Replace(_sql._table_index, _target);
        }

        // 按语句类型解析受支持的语法，完成列与参数校验后应用所有安全改写
        std::string Run(std::uint32_t max_rows, std::size_t params)
        {
            // 1. 进入 SELECT、行级写入或结构描述对应的语法解析分支。
            if (_sql._kind == DBSql::Kind::Select)
                // Select 只接受当前解析器实现的单表子集，并记录所需的标识符改写。
                Select(max_rows);
            else if (_sql._kind == DBSql::Kind::Write)
                // Write 校验目标列、WHERE 和 VALUES，避免把不受支持的写入语法交给驱动。
                Write();
            else
                _pos = _sql._table_index + 1;

            // 2. 必须消费完全部 token，且 SQL 中的占位符数必须与调用方参数数一致。
            if (_pos != _tokens.size() || _params != params)
                Reject();

            // 3. 按 token 在原文中的位置执行改写，未修改片段（包括字面值和注释）原样保留。
            std::sort(_edits.begin(), _edits.end(),
                      [](const auto &left, const auto &right)
                      { return left.offset < right.offset; });
            std::string result;
            std::size_t copied = 0;
            for (const auto &edit : _edits)
            {
                result += _sql._sql.substr(copied, edit.offset - copied);
                result += edit.text;
                copied = edit.offset + edit.length;
            }
            // 4. 只复制到最后一个 token，舍弃尾部分隔符；无 LIMIT 的 SELECT 追加一行缓冲上限。
            result += _sql._sql.substr(copied, _tokens.back().offset + _tokens.back().length - copied);
            if (_sql._kind == DBSql::Kind::Select && !_has_limit)
                result += " LIMIT " + std::to_string(static_cast<std::uint64_t>(max_rows) + 1);
            return result;
        }

    private:
        struct Edit
        {
            std::size_t offset; // 原 SQL 中需要替换的起始字节。
            std::size_t length; // 原片段长度。
            std::string text;   // 替换后的标识符或投影。
        };

        bool At(std::string_view value) const
        {
            return _pos < _tokens.size() && _tokens[_pos].is(value);
        }

        bool Take(std::string_view value)
        {
            if (!At(value))
                return false;
            ++_pos;
            return true;
        }

        void Expect(std::string_view value)
        {
            if (!Take(value))
                Reject();
        }

        std::string Name()
        {
            if (_pos == _tokens.size())
                Reject();
            const auto &token = _tokens[_pos++];
            return Identifier(Raw(_sql._sql, token), token, _sql._dialect);
        }

        void Replace(std::size_t index, std::string text)
        {
            _edits.push_back({_tokens[index].offset, _tokens[index].length, std::move(text)});
        }

        static bool Same(std::string_view left, std::string_view right)
        {
            return Utils::ToAsciiLower(left) == Utils::ToAsciiLower(right);
        }

        // 校验列引用属于授权表；带限定词时还要求限定词是原表名或其别名。
        void Column(bool aliases = false)
        {
            const auto begin = _pos;
            auto name = Name();
            const bool qualified = Take(".");
            if (qualified)
            {
                if (!Same(name, _alias.empty() ? _sql._table : _alias))
                    Reject();
                if (_alias.empty())
                    // 没有别名时将限定词也改成最终目标表，令查询能在副本上执行。
                    Replace(begin, _target);
                name = Name();
            }
            const auto matches = [&](const std::string &column)
            { return Same(name, column); };
            // 别名仅用于表达式引用；实际列仍须属于授权 schema 的可见列集合。
            if (std::none_of(_columns.begin(), _columns.end(), matches) &&
                !(aliases && !qualified && std::any_of(_aliases.begin(), _aliases.end(), matches)))
                Reject();
        }

        // 按 token 类型消费一个操作数；递归深度受限，列名最终交由 Column 做权限校验。
        void Atom(bool aliases, unsigned depth)
        {
            if (depth > 32 || _pos == _tokens.size())
                Reject();
            if (Take("+") || Take("-") || Take("not"))
                return Atom(aliases, depth + 1);
            if (Take("("))
            {
                // 括号内仍用同一表达式规则递归校验，避免括号绕过列权限或语法限制。
                Expression(aliases, depth + 1);
                Expect(")");
                return;
            }
            if (Take("?"))
            {
                // 记录占位符个数，Run 最后会与驱动绑定参数个数核对。
                ++_params;
                return;
            }
            if (Take("null") || Take("true") || Take("false"))
                return;
            const auto &token = _tokens[_pos];
            const auto raw = Raw(_sql._sql, token);
            if (raw.front() == '\'')
            {
                ++_pos;
                return;
            }
            if (Utils::IsAsciiDigit(raw.front()) || At("."))
            {
                const auto start = token.offset;
                auto end = start;
                while (_pos < _tokens.size() && _tokens[_pos].offset == end)
                {
                    const auto &part = _tokens[_pos];
                    const bool exponent_sign = end > start && (_sql._sql[end - 1] == 'e' || _sql._sql[end - 1] == 'E') &&
                                               (part.is("+") || part.is("-"));
                    if (part.kind != SQLValidator::Kind::Word && !part.is(".") && !exponent_sign)
                        break;
                    end += part.length;
                    ++_pos;
                }
                double value;
                if (!Utils::ParseFiniteDouble(_sql._sql.substr(start, end - start), value))
                    Reject();
                return;
            }
            if (_pos + 1 < _tokens.size() && _tokens[_pos + 1].is("("))
            {
                // 函数名须由 Function 白名单确认，参数仍递归经过表达式校验。
                Function(aliases, depth + 1);
                return;
            }
            // 不是字面值、参数或函数时按列名处理，避免把未知标识符当作 SQL 关键字放行。
            Column(aliases);
        }

        // 只允许白名单函数，递归校验其参数表达式；COUNT(*) 是唯一接受星号的形式。
        void Function(bool aliases, unsigned depth)
        {
            const auto &token = _tokens[_pos++];
            if (token.kind != SQLValidator::Kind::Word || !SQLValidator::oneOf(token.text, {"count", "sum", "avg", "min", "max", "coalesce", "round", "abs", "lower", "upper", "length", "trim", "substr", "concat"}))
                Reject();
            Expect("(");
            if (!(token.is("count") && Take("*")))
            {
                Take("distinct");
                // 每个函数实参都使用统一表达式解析器，嵌套函数和参数计数规则保持一致。
                do
                {
                    Expression(aliases, depth);
                } while (Take(","));
            }
            Expect(")");
        }

        // 解析一个受限表达式：操作数之间只接受实现支持的比较、逻辑和算术运算符。
        void Expression(bool aliases = false, unsigned depth = 0)
        {
            // 先解析左侧操作数，再循环消费当前支持的运算符及其右操作数。
            Atom(aliases, depth);
            while (_pos < _tokens.size())
            {
                if (Take("is"))
                {
                    Take("not");
                    Expect("null");
                }
                else if (Take("in"))
                {
                    Expect("(");
                    do
                    {
                        Atom(aliases, depth + 1);
                    } while (Take(","));
                    Expect(")");
                }
                else if (Take("between"))
                {
                    Atom(aliases, depth + 1);
                    Expect("and");
                    Atom(aliases, depth + 1);
                }
                else if (Take("<"))
                {
                    if (!Take("="))
                        Take(">");
                    Atom(aliases, depth);
                }
                else if (Take(">") || Take("!"))
                {
                    Take("=");
                    Atom(aliases, depth);
                }
                else if (Take("=") || Take("+") || Take("-") || Take("*") || Take("/") || Take("%") ||
                         Take("and") || Take("or") || Take("like"))
                    Atom(aliases, depth);
                else
                    break;
            }
        }

        std::uint64_t Unsigned()
        {
            if (_pos == _tokens.size())
                Reject();
            const auto raw = Raw(_sql._sql, _tokens[_pos++]);
            std::uint64_t number;
            // from_chars 必须完整消费 token，避免接受负数、溢出或带尾随字符的 LIMIT/OFFSET。
            const auto parsed = std::from_chars(raw.data(), raw.data() + raw.size(), number);
            if (parsed.ec != std::errc{} || parsed.ptr != raw.data() + raw.size())
                Reject();
            return number;
        }

        void Select(std::uint32_t max_rows)
        {
            // 1. 先从已定位的 FROM 表之后读取别名，供投影中的限定列校验使用。
            _pos = _sql._table_index + 1;
            // Name 统一处理普通/引用标识符；别名保留给 Column 校验限定列。
            if (Take("as"))
                _alias = Name();

            // 2. 回到 SELECT 投影，逐个检查表达式；星号展开成授权表的显式列名。
            const auto clauses = _pos;
            _pos = 1;
            Take("distinct");
            do
            {
                const auto star = _pos;
                if (Take("*"))
                    Replace(star, DBQueryUtils::QuoteColumns(_database, _columns));
                else
                {
                    // 投影表达式通过白名单语法解析，同时收集 ? 参数数及 SELECT 别名。
                    Expression();
                    if (Take("as"))
                        _aliases.push_back(Name());
                }
            } while (Take(","));
            Expect("from");
            if (_pos != _sql._table_index)
                Reject();

            // 3. 回到 FROM 后继续解析 WHERE、GROUP BY、HAVING 和 ORDER BY。
            _pos = clauses;
            if (Take("where"))
                Expression();
            if (Take("group"))
            {
                Expect("by");
                do
                {
                    // GROUP/HAVING/ORDER 可引用已登记的 SELECT 别名，但仍需校验真实列来源。
                    Expression(true);
                } while (Take(","));
            }
            if (Take("having"))
                Expression(true);
            if (Take("order"))
            {
                Expect("by");
                do
                {
                    Expression(true);
                    if (!Take("asc"))
                        Take("desc");
                } while (Take(","));
            }

            // 4. 校验可选 LIMIT/OFFSET，限制显式请求的行数不超过服务上限。
            _has_limit = Take("limit");
            if (_has_limit)
            {
                if (Unsigned() > max_rows)
                    throw Chat2DataException(ErrorCode::DB_RESULT_LIMIT);
                if (Take("offset"))
                    Unsigned();
            }
        }

        void Write()
        {
            _pos = _sql._table_index + 1;

            // 1. UPDATE 必须逐项校验 SET 目标列和值表达式。
            if (_tokens.front().is("update"))
            {
                Expect("set");
                do
                {
                    // Column 确认被修改列存在且可见，Expression 校验赋值来源及占位符。
                    Column();
                    Expect("=");
                    Expression();
                } while (Take(","));
            }

            // 2. UPDATE/DELETE 必须带 WHERE；条件通过受限表达式解析器逐列校验。
            if (_tokens.front().is("update") || _tokens.front().is("delete"))
            {
                Expect("where");
                // 与驱动层安全检查配合，逐列检查 WHERE，且不允许无条件修改。
                Expression();
                return;
            }

            // 3. INSERT/REPLACE 校验列列表；若省略列表，展开全部可见列以排除内部行序列。
            if (Take("("))
            {
                do
                {
                    // INSERT 指定的每一列都必须属于当前表的可见列。
                    Column();
                } while (Take(","));
                Expect(")");
            }
            else
                _edits.front().text += " (" + DBQueryUtils::QuoteColumns(_database, _columns) + ")";

            // 4. 校验 VALUES 中每个值表达式及其占位符，Run 随后核对参数总数。
            Expect("values");
            do
            {
                Expect("(");
                do
                {
                    Expression();
                } while (Take(","));
                Expect(")");
            } while (Take(","));
        }

        const DBSql &_sql;
        const IDatabase &_database;
        const Tokens &_tokens;
        const std::vector<std::string> _columns;
        std::string _target, _alias;
        std::vector<std::string> _aliases;
        std::vector<Edit> _edits;
        std::size_t _pos = 0;
        std::size_t _params = 0;
        bool _has_limit = false;
    };

    std::string DBSql::Bind(const IDatabase &database, const TableInfo &visible, std::string_view actual, std::uint32_t max_rows, std::size_t params) const
    {
        // 使用已选定的实际表名和可见 schema 建解析器，再一次性校验参数并生成改写后的 SQL。
        return DBSqlParser(*this, database, visible, actual).Run(max_rows, params);
    }
}

#include "aiPlan.hpp"

#include "errorHandler.hpp"
#include "utils.hpp"

#include <algorithm>
#include <utility>

namespace chat2data
{
    namespace
    {
        using namespace chat2Data;

        [[noreturn]] void RejectPlan()
        {
            throw Chat2DataException(ErrorCode::AI_QUERY_REJECTED);
        }

        const Json::Value &List(const Json::Value &object, const char *key)
        {
            const auto &items = object[key];
            if (!items.isNull() && !items.isArray())
                RejectPlan();
            return items;
        }

        std::string Quote(const std::string &name)
        {
            // 将标识符内的反引号成对写入，保留列名或别名中的原字符。
            std::string quoted = "`";
            for (const char ch : name)
            {
                quoted += ch;
                if (ch == '`')
                    quoted += ch;
            }
            return quoted + '`';
        }

        template <typename Range, typename Format>
        std::string Join(const Range &items, std::string_view separator, Format format)
        {
            std::string result;
            for (const auto &item : items)
            {
                if (!result.empty())
                    result += separator;
                result += format(item); // result逐项格式化之后进行拼接
            }
            return result;
        }

        void Param(ExecuteSQLRequest &request, const Json::Value &value)
        {
            // 将 JSON 值按原有类型绑定到 SQL 占位符，数据库服务负责取出参数。
            auto &param = *request.add_params();
            if (value.isNull())
                param.set_null_value(DATABASE_NULL_VALUE);
            else if (value.isBool())
                param.set_bool_value(value.asBool());
            else if (value.isString())
                param.set_string_value(value.asString());
            else if (value.type() != Json::realValue && value.isInt64())
                param.set_int_value(value.asInt64());
            else if (value.type() == Json::realValue)
                param.set_double_value(value.asDouble());
            else
                RejectPlan();
        }

        // SQL 和确认预览共用表达式树。列由授权表结构校验，常量由调用方绑定或展示。
        template <typename Column, typename Literal>
        std::string Expression(const Json::Value &node, const Column &column, const Literal &literal, unsigned depth = 0)
        {
            if (depth > 12 || node.isArray())
                RejectPlan();
            if (!node.isObject())
                return literal(node);
            if (node.isMember("column"))
            {
                if (node.size() != 1)
                    RejectPlan();
                return column(Utils::ReadJsonString(node, "column"));
            }
            const auto op = Utils::ToAsciiLower(Utils::ReadJsonString(node, "op"));
            const auto &args = List(node, "args");
            if (node.size() != 2 || args.empty() || args.size() > 32)
                RejectPlan();
            const auto operand = [&](const auto &child)
            {
                return Expression(child, column, literal, depth + 1);
            };
            if (SQLValidator::oneOf(op, {"+", "-", "*", "/", "%"}))
            {
                if (args.size() != 2 || ((op == "/" || op == "%") && args[1].isNumeric() && args[1].asDouble() == 0))
                    RejectPlan();
                return "(" + Join(args, " " + op + " ", operand) + ")";
            }
            const auto count = args.size();
            const bool valid = (SQLValidator::oneOf(op, {"abs", "lower", "upper", "length", "trim"}) && count == 1) ||
                               (op == "round" && count <= 2) ||
                               (op == "substr" && (count == 2 || count == 3)) ||
                               (op == "coalesce" && count >= 2) || op == "concat";
            if (!valid)
                RejectPlan();
            return op + "(" + Join(args, ", ", operand) + ")";
        }

        // 来自数据库的空值单独表示，避免把空字符串或零解释成缺失数据。
        Json::Value RowValue(const DatabaseRow &row, int index)
        {
            if (index < row.nulls_size() && row.nulls(index))
                return {};
            return row.cells(index);
        }
    }

    std::string DescribeExpression(const Json::Value &expression)
    {
        Json::StreamWriterBuilder writer;
        writer["indentation"] = "";
        writer["emitUTF8"] = true;
        return Expression(expression, Quote, [&](const auto &value) { return Json::writeString(writer, value); });
    }

    AIPlan BuildAIPlan(const Json::Value &plan, const chat2Data::DatabaseTableSchema &schema, const std::string &table)
    {
        AIPlan result;
        const auto operation = Utils::ReadJsonString(plan, "operation");
        // 后端只接受数据库提供的可见列，列名和表名统一加标识符引号。
        const auto column = [&](const std::string &name)
        {
            if (std::none_of(schema.column_info().begin(), schema.column_info().end(),
                             [&](const auto &item)
                             { return item.name() == name; }))
                RejectPlan();
            return Quote(name);
        };
        const auto expression = [&](const Json::Value &node)
        {
            if (!node.isObject())
                RejectPlan();
            return Expression(node, column, [&](const auto &value)
            {
                Param(result.statement, value);
                return std::string("?");
            });
        };
        const auto &filters = List(plan, "filters");
        const auto where = [&]
        {
            // 条件值按占位符的顺序收集，空值比较转换为 SQL 的 IS NULL 语义。
            const auto conditions = Join(filters, " AND ", [&](const auto &filter)
                                         {
                                            const auto name = column(Utils::ReadJsonString(filter, "column"));
                                            const auto op = Utils::ToAsciiLower(Utils::ReadJsonString(filter, "operator"));
                                            if (op == "in" || op == "between")
                                            {
                                                const auto &items = List(filter, "value");
                                                if (items.empty() || (op == "between" && items.size() != 2))
                                                    RejectPlan();
                                                const auto params = Join(items, op == "in" ? ", " : " AND ", [&](const auto &v)
                                                {
                                                    Param(result.statement, v);
                                                    return std::string("?");
                                                });
                                                return name + (op == "in" ? " IN (" + params + ")" : " BETWEEN " + params);
                                            }
                                            if (!filter.isMember("value") || !SQLValidator::oneOf(op, {"=", "!=", "<>", "<", "<=", ">", ">=", "like"}))
                                                RejectPlan();
                                            const auto &value = filter["value"];
                                            if (value.isNull())
                                            {
                                                if (op == "=")
                                                    return name + " IS NULL";
                                                if (op == "!=" || op == "<>")
                                                    return name + " IS NOT NULL";
                                                RejectPlan();
                                            }
                                            Param(result.statement, value);
                                            return name + " " + op + " ?"; });
            return conditions.empty() ? std::string{} : " WHERE " + conditions;
        };

        std::string sql;
        if (operation == "select")
        {
            result.query = true;
            // 记录返回列的别名，排序可以引用聚合结果的别名。
            std::vector<std::string> aliases;
            const auto &fields = List(plan, "select");
            const auto projection = Join(fields, ", ", [&](const auto &field)
                                         {
                                            const auto name = Utils::ReadJsonString(field, "column");
                                            const auto aggregate = Utils::ToAsciiLower(Utils::ReadJsonString(field, "aggregate"));
                                            const auto alias = Utils::ReadJsonString(field, "alias");
                                            if (field.isMember("expression") && (!name.empty() || alias.empty()))
                                                RejectPlan();
                                            // 单独的星号表示所有可见列，数据库服务会按当前表展开。
                                            if (fields.size() == 1 && name == "*" && aggregate.empty() && alias.empty())
                                                return name;
                                            if (!aggregate.empty() && !SQLValidator::oneOf(aggregate, {"count", "sum", "avg", "min", "max"}))
                                                RejectPlan();
                                            auto projection = field.isMember("expression") ? expression(field["expression"]) :
                                                name == "*" && aggregate == "count" ? "*" : column(name);
                                            if (!aggregate.empty())
                                                projection = aggregate + "(" + projection + ")";
                                            if (!alias.empty())
                                            {
                                                aliases.push_back(alias);
                                                projection += " AS " + Quote(alias);
                                            }
                                            return projection; });
            sql = "SELECT " + (projection.empty() ? "*" : projection) + " FROM " + Quote(table);
            sql += where();
            // GROUP BY 只使用原表中的真实字段，与排序可用的别名区分。
            const auto group = Join(List(plan, "groupBy"), ", ", [&](const auto &item)
                                    {
                                        if (!item.isString())
                                            RejectPlan();
                                        return column(item.asString()); });
            if (!group.empty())
                sql += " GROUP BY " + group;
            const auto order = Join(List(plan, "orderBy"), ", ", [&](const auto &item)
                                    {
                                        const auto name = Utils::ReadJsonString(item, "column");
                                        const auto direction = Utils::ToAsciiLower(Utils::ReadJsonString(item, "direction"));
                                        if (!direction.empty() && direction != "asc" && direction != "desc")
                                            RejectPlan();
                                        return (std::find(aliases.begin(), aliases.end(), name) == aliases.end() ?
                                                column(name) : Quote(name)) + (direction.empty() ? "" : " " + direction); });
            if (!order.empty())
                sql += " ORDER BY " + order;
            result.chart = plan["chart"];
        }
        else if (operation == "insert" || operation == "update")
        {
            const auto &values = List(plan, "values");
            // 多行新增按首列重复划分行，每行必须具有完全相同且不重复的字段。
            const bool insert = operation == "insert";
            if (values.empty() || (insert ? !filters.empty() : filters.empty()))
                RejectPlan();

            // 先绑定写入值，再生成 WHERE，保持参数顺序与占位符一致。
            std::vector<std::string> names;
            std::string fields, placeholders;
            unsigned pos = 0;
            bool repeated = false;
            for (const auto &item : values)
            {
                const auto name = column(Utils::ReadJsonString(item, "column"));
                if (insert && !names.empty() && name == names.front())
                {
                    if (pos != names.size())
                        throw Chat2DataException(ErrorCode::AI_QUERY_REJECTED, ErrorDetail::Layout);
                    repeated = true;
                    pos = 0;
                }
                if (repeated)
                {
                    if (pos >= names.size() || name != names[pos])
                        throw Chat2DataException(ErrorCode::AI_QUERY_REJECTED, ErrorDetail::Layout);
                }
                else
                {
                    if (std::find(names.begin(), names.end(), name) != names.end())
                        throw Chat2DataException(ErrorCode::AI_QUERY_REJECTED, ErrorDetail::Layout);
                    names.push_back(name);
                    if (pos) fields += ", ";
                    fields += name;
                }
                if (item.isMember("expression"))
                {
                    if (insert || item.isMember("value"))
                        RejectPlan();
                    fields += "=" + expression(item["expression"]);
                }
                else
                {
                    if (!item.isMember("value"))
                        RejectPlan();
                    Param(result.statement, item["value"]);
                    if (insert)
                        placeholders += pos ? ", ?" : (repeated ? "), (?" : "(?");
                    else
                        fields += "=?";
                }
                ++pos;
            }
            if (pos != names.size())
                throw Chat2DataException(ErrorCode::AI_QUERY_REJECTED, ErrorDetail::Layout);
            if (insert)
                sql = "INSERT INTO " + Quote(table) + " (" + fields + ") VALUES " + placeholders + ")";
            else
                sql = "UPDATE " + Quote(table) + " SET " + fields + where();
        }
        else if (operation == "delete" && !filters.empty())
            sql = "DELETE FROM " + Quote(table) + where();
        else
            RejectPlan();

        // 同一套 SQL 模板要通过 MySQL 和 SQLite 校验，数据库服务再按当前连接执行。
        const auto access = result.query ? SQLAccess::Read : SQLAccess::Write;
        if (!SQLValidator::Check(sql, SQLDialect::MySQL, access).empty() || !SQLValidator::Check(sql, SQLDialect::SQLite, access).empty())
            RejectPlan();
        result.statement.set_sql(sql);
        return result;
    }

    Json::Value AIQueryRows(const google::protobuf::RepeatedPtrField<std::string> &columns, const google::protobuf::RepeatedPtrField<chat2Data::DatabaseRow> &rows)
    {
        // 列名和每行单元格保持数据库返回的顺序，模型可以按同一位置对应。
        Json::Value data(Json::objectValue);
        data["columns"] = Json::Value(Json::arrayValue);
        data["rows"] = Json::Value(Json::arrayValue);
        for (const auto &column : columns)
            data["columns"].append(column);
        for (const auto &row : rows)
        {
            Json::Value cells(Json::arrayValue);
            for (int index = 0; index < row.cells_size(); ++index)
                cells.append(RowValue(row, index));
            data["rows"].append(std::move(cells));
        }
        return data;
    }

    chat2Data::AIAnalysisResult BuildAICharts(const Json::Value &chart, const chat2Data::ExecuteSQLResult &result)
    {
        using namespace chat2Data;
        AIAnalysisResult analysis;
        if (!chart.isObject())
            return analysis;
        const auto type = Utils::ReadJsonString(chart, "type");
        if (type != "bar" && type != "pie")
            return analysis;
        // 图表列名取自查询结果，聚合后的列也能通过别名找到
        const auto label = std::find(result.columns().begin(), result.columns().end(), Utils::ReadJsonString(chart, "nameColumn"));
        const auto value = std::find(result.columns().begin(), result.columns().end(), Utils::ReadJsonString(chart, "valueColumn"));
        if (label == result.columns().end() || value == result.columns().end())
            return analysis;
        const int label_index = static_cast<int>(label - result.columns().begin());
        const int value_index = static_cast<int>(value - result.columns().begin());
        AIChart item;
        item.set_type(type == "bar" ? AI_CHART_TYPE_BAR : AI_CHART_TYPE_PIE);
        item.set_title(Utils::ReadJsonString(chart, "title"));
        for (const auto &row : result.rows())
        {
            // 用实际返回行生成图表数据点，空值跳过，饼图只使用非负数值。
            double number;
            if (row.cells_size() <= std::max(label_index, value_index) ||
                RowValue(row, label_index).isNull() || RowValue(row, value_index).isNull() ||
                !Utils::ParseFiniteDouble(row.cells(value_index), number) || (type == "pie" && number < 0))
                continue;
            auto *point = item.add_data();
            point->set_name(row.cells(label_index));
            point->set_value(number);
        }
        if (!item.data().empty())
            *analysis.add_charts() = std::move(item);
        return analysis;
    }

    Json::Value EncodeAIAnalysis(const chat2Data::AIAnalysisResult &result)
    {
        // ModelBridge 的消息正文是字符串，图表转成 JSON 后和回答一起保存
        Json::Value json(Json::objectValue);
        json["charts"] = Json::Value(Json::arrayValue);
        for (const auto &chart : result.charts())
        {
            Json::Value item(Json::objectValue);
            item["type"] = chart.type() == chat2Data::AI_CHART_TYPE_BAR ? "bar" : "pie";
            item["title"] = chart.title();
            item["data"] = Json::Value(Json::arrayValue);
            for (const auto &point : chart.data())
            {
                Json::Value entry(Json::objectValue);
                entry["name"] = point.name();
                entry["value"] = point.value();
                item["data"].append(std::move(entry));
            }
            json["charts"].append(std::move(item));
        }
        return json;
    }

    chat2Data::AIAnalysisResult DecodeAIAnalysis(const Json::Value &value)
    {
        // 历史读取恢复为与流式图表帧相同的协议类型。
        using namespace chat2Data;
        AIAnalysisResult result;
        for (const auto &item : value["charts"])
        {
            auto *chart = result.add_charts();
            chart->set_type(item["type"].asString() == "bar" ? AI_CHART_TYPE_BAR : AI_CHART_TYPE_PIE);
            chart->set_title(item["title"].asString());
            for (const auto &entry : item["data"])
            {
                auto *point = chart->add_data();
                point->set_name(entry["name"].asString());
                point->set_value(entry["value"].asDouble());
            }
        }
        return result;
    }
}

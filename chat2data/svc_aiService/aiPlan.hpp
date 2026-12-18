#pragma once

#include "aiService.pb.h"
#include "dbService.pb.h"

#include <json/json.h>
#include <string>

namespace chat2data
{
    struct AIPlan
    {
        bool query = false;                     // 区分直接执行的查询和待确认的写入
        chat2Data::ExecuteSQLRequest statement; // SQL 模板和绑定参数，数据范围由业务补齐。
        Json::Value chart;                      // 模型建议的图表类型及结果列，可为空。
    };

    /**
     * @brief 根据授权表结构生成单表 SQL 模板和绑定参数。
     * @param plan 模型给出的读写计划。
     * @param schema 数据库返回的表结构，用于核对列名。
     * @param table 已核对的数据库实际表名。
     */
    AIPlan BuildAIPlan(const Json::Value &plan, const chat2Data::DatabaseTableSchema &schema, const std::string &table);
    // 用与执行相同的运算顺序展示待确认的公式。
    std::string DescribeExpression(const Json::Value &expression);
    // 样本和查询结果共用同一种列、行结构，按原顺序整理并保留 SQL 空值。
    Json::Value AIQueryRows(const google::protobuf::RepeatedPtrField<std::string> &columns, const google::protobuf::RepeatedPtrField<chat2Data::DatabaseRow> &rows);
    // 用实际结果生成柱状图或饼图，缺少合适数据时返回空图表列表。
    chat2Data::AIAnalysisResult BuildAICharts(const Json::Value &chart, const chat2Data::ExecuteSQLResult &result);
    // 将图表转换成历史消息保存的 JSON 结构。
    Json::Value EncodeAIAnalysis(const chat2Data::AIAnalysisResult &result);
    // 将历史消息中的图表还原为 RPC 返回结构。
    chat2Data::AIAnalysisResult DecodeAIAnalysis(const Json::Value &value);
}

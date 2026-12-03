#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

struct sqlite3;

namespace chat2data
{
    struct ExcelSheetRecord
    {
        std::string worksheet;  // 工作簿中的原始工作表名。
        std::string table;      // 导入后分配的 MySQL 动态表名。
        std::string row_column; // 维护原始行序的内部列名。
        std::uint64_t rows = 0; // 数据行数，表头单独记录在列定义中。
        bool dropped = false;   // 对应动态表已完成清理。
    };

    struct ExcelBatch
    {
        enum class State
        {
            Creating, // 已登记表名，等待建表和写入。
            Complete, // 批次数据已提交，可返回已有映射。
            Sealed,   // 批次已封存，等待逐表清理。
            Cleaned   // 批次已清理，保留封存记录。
        };

        std::string file;                     // 业务文件 ID。
        std::string source;                   // 原件的 FastDFS ID。
        std::string user;                     // 文件所属用户。
        State state = State::Creating;        // 当前导入或清理状态。
        std::vector<ExcelSheetRecord> sheets; // 按工作簿原顺序保存的工作表记录。
    };

    // 持久化上传批次的所有权、表名、行序和清理进度，覆盖 MySQL DDL 的独立提交边界。
    class DBManifest
    {
        using Database = std::unique_ptr<sqlite3, int (*)(sqlite3 *)>;

    public:
        static constexpr char kTablePrefix[] = "c2d_xl_"; // 保存在mysql中的动态表名前缀，服务内部使用
        /**
         * @brief 校验物理表名是否符合本服务的 Excel 命名格式。
         */
        static bool IsTableName(std::string_view table);

        /**
         * @brief 独占服务状态目录并打开持久化清单。
         */
        explicit DBManifest(const std::filesystem::path &directory);
        ~DBManifest();

        /**
         * @brief 按业务文件和原件 ID 查询批次及工作表记录。
         */
        std::optional<ExcelBatch> Find(const std::string &file, const std::string &source);
        /**
         * @brief 列出待恢复的文件和原件批次，供调用方加文件锁后重新读取详情。
         */
        std::vector<std::pair<std::string, std::string>> Pending(bool include_completed);

        /**
         * @brief 在建表前原子登记整组工作表，也可登记仅封存的批次。
         */
        void Add(const ExcelBatch &batch);
        /**
         * @brief 写入批次状态，记录导入完成、封存或清理完成。
         */
        void SetState(const ExcelBatch &batch, ExcelBatch::State state);
        /**
         * @brief 记录指定表清理完成，供后续重试跳过。
         */
        void MarkDropped(const ExcelBatch &batch, const std::string &table);

    private:
        ExcelBatch Read(std::string file, std::string source, std::string user, ExcelBatch::State state);
        Database _database;
        int _lock_fd = -1; // 持有节点对状态目录的独占文件锁。
        std::mutex _mutex; // 串行化清单读写及事务。
    };
}

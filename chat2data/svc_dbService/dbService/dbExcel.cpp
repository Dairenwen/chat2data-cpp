#include "dbExcel.hpp"

#include "BreezeLog.hpp"
#include "dbBusiness.hpp"
#include "dbSql.hpp"

#include <algorithm>
#include <charconv>
#include <fcntl.h>
#include <set>
#include <sqlite3.h>
#include <sys/file.h>
#include <unistd.h>
#include <unordered_set>
#include <utility>

namespace chat2data
{
    // 工作表类型推断及参数化建表和写入。
    namespace
    {
        using ExcelState = ExcelBatch::State;

        // 单条会话和整批文件共用释放流程。断开专属连接后再移除记录，失败项留给重试。
        template <typename Matches>
        void ReleaseCopies(DBConnMgr::Connection &connection, Matches matches)
        {
            for (auto it = connection.backups.begin(); it != connection.backups.end();)
            {
                if (matches(it->first))
                {
                    DBDeadline::Check(it->second.database->disconnect(), ErrorCode::DB_CLEANUP_FAILED);
                    it = connection.backups.erase(it);
                }
                else
                    ++it;
            }
        }

        struct ExcelImportPlan
        {
            std::string row_column;         // 与工作表列名区分的内部行序列。
            std::vector<std::string> types; // 完整检查工作表后确定的入库类型。
        };

        bool SameSource(const DBFile &file, const std::string &source)
        {
            return file.info.fileExt == "xlsx" && file.info.fdfsFileId && *file.info.fdfsFileId == source;
        }

        constexpr std::size_t kMaxTextBytes = 65535;
        constexpr std::size_t kInsertBytes = 512 * 1024;
        constexpr std::int64_t kExactDoubleInteger = 1LL << 53;

        std::optional<std::string> NormalizeDate(std::string_view text)
        {
            if (text.size() != 10)
                return std::nullopt;
            std::string date;
            if ((text[4] == '-' || text[4] == '/' || text[4] == '.') && text[7] == text[4])
                date = std::string(text);
            else if ((text[2] == '-' || text[2] == '/') && text[5] == text[2])
                date = std::string(text.substr(6, 4)) + "-" + std::string(text.substr(0, 2)) + "-" +
                       std::string(text.substr(3, 2));
            else
                return std::nullopt;
            date[4] = date[7] = '-';
            text = date;
            const auto number = [](std::string_view part)
            {
                return std::all_of(part.begin(), part.end(), Utils::IsAsciiDigit);
            };
            if (!number(text.substr(0, 4)) || !number(text.substr(5, 2)) || !number(text.substr(8)))
                return std::nullopt;
            const auto two = [](char a, char b)
            { return 10 * (a - '0') + (b - '0'); };
            const int year = two(text[0], text[1]) * 100 + two(text[2], text[3]);
            const int month = two(text[5], text[6]);
            const int day = two(text[8], text[9]);
            constexpr int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
            const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
            if (year < 1000 || month < 1 || month > 12 || day < 1 || day > days[month - 1] + (month == 2 && leap))
                return std::nullopt;
            return date;
        }

        std::optional<PreparedParam> Convert(const chat2Data::CellData &cell, std::string_view type)
        {
            if (cell.type() == "Empty")
                return PreparedParam{std::monostate{}};
            const auto &value = cell.value();
            if (type == "TEXT")
                return PreparedParam{value};
            if (cell.type() == "Error")
                return std::nullopt;
            if (type == "DATE")
            {
                auto date = NormalizeDate(value);
                return date ? std::optional<PreparedParam>(std::move(*date)) : std::nullopt;
            }
            if (type == "BOOLEAN")
            {
                const auto lower = Utils::ToAsciiLower(Utils::TrimAsciiWhitespace(value));
                if (SQLValidator::oneOf(lower, {"true", "t", "yes", "y"}))
                    return PreparedParam{true};
                if (SQLValidator::oneOf(lower, {"false", "f", "no", "n"}))
                    return PreparedParam{false};
                if (cell.type() == "Boolean" && (value == "0" || value == "1"))
                    return PreparedParam{value == "1"};
                return std::nullopt;
            }

            auto digits = std::string_view(value);
            if (!digits.empty() && (digits.front() == '-' || digits.front() == '+'))
                digits.remove_prefix(1);
            const bool integer = !digits.empty() && std::all_of(digits.begin(), digits.end(), Utils::IsAsciiDigit);
            // 标识文本和需要完整保存的大整数保留在文本列。
            if (integer && digits.size() > 1 && digits.front() == '0')
                return std::nullopt;
            if (integer)
            {
                std::int64_t result;
                const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);
                if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size())
                    return std::nullopt;
                if (type == "BIGINT")
                    return PreparedParam{result};
                if (result < -kExactDoubleInteger || result > kExactDoubleInteger)
                    return std::nullopt;
                return PreparedParam{static_cast<double>(result)};
            }
            double result;
            return type == "DOUBLE" && Utils::ParseFiniteDouble(value, result) ? std::optional<PreparedParam>(result) : std::nullopt;
        }

        ExcelImportPlan PlanExcelSheet(const chat2Data::WorksheetData &sheet)
        {
            // 1. 校验工作表名称、列数以及总行列数与实际解析结果一致。
            if (sheet.name().empty() || !Utils::IsValidUtf8Length(sheet.name(), 32) ||
                sheet.columns_size() == 0 || sheet.columns_size() > 1016 ||
                sheet.total_cols() != sheet.columns_size() || sheet.total_rows() - 1LL != sheet.rows_size())
                throw Chat2DataException(ErrorCode::DB_INVALID_INPUT);

            // 2. 校验列名合法且不重复，并记录解析服务提供的初始类型。
            ExcelImportPlan plan;
            std::unordered_set<std::string> names;
            for (const auto &column : sheet.columns())
            {
                if (column.name().empty() || column.name().find('\0') != std::string::npos ||
                    !Utils::IsValidUtf8Length(column.name(), 64) ||
                    !names.insert(Utils::ToAsciiLower(column.name())).second ||
                    !SQLValidator::oneOf(column.type(), {"TEXT", "BIGINT", "DOUBLE", "BOOLEAN", "DATE"}))
                    throw Chat2DataException(ErrorCode::DB_INVALID_INPUT);
                plan.types.push_back(column.type());
            }

            // 3. 生成不与用户列冲突的内部行序列列名，保留原始 Excel 行顺序。
            plan.row_column = "_c2d_row";
            for (unsigned suffix = 2; names.count(plan.row_column) != 0; ++suffix)
                plan.row_column = "_c2d_row_" + std::to_string(suffix);

            // 4. 扫描全部单元格做最终兼容性检查；样本外或越界值不兼容时将整列降级为 TEXT。
            for (const auto &row : sheet.rows())
            {
                if (row.cells_size() != sheet.columns_size())
                    throw Chat2DataException(ErrorCode::DB_INVALID_INPUT);
                for (int i = 0; i < row.cells_size(); ++i)
                {
                    const auto &cell = row.cells(i);
                    if (cell.value().size() > kMaxTextBytes || !Utils::IsValidUtf8Length(cell.value(), kMaxTextBytes) ||
                        !SQLValidator::oneOf(cell.type(), {"Empty", "Integer", "Float", "Boolean", "String", "Error"}))
                        throw Chat2DataException(ErrorCode::DB_INVALID_INPUT);
                    // Convert 只做“能否无损写入”检查；单个值不兼容就把整列放宽为 TEXT。
                    if (plan.types[i] != "TEXT" && !Convert(cell, plan.types[i]))
                        plan.types[i] = "TEXT";
                }
            }
            return plan;
        }

        void CreateExcelSheet(IDatabase &database, const chat2Data::WorksheetData &sheet, const ExcelImportPlan &plan, const std::string &table)
        {
            // 1. 按已校验的列名和最终入库类型生成动态表的列定义。 驱动将协议中的逻辑类型映射为 MySQL 可执行的列类型。
            std::string sql = "CREATE TABLE " + database.quoteIdentifier(table) + " (";
            for (int i = 0; i < sheet.columns_size(); ++i)
                sql += database.quoteIdentifier(sheet.columns(i).name()) + " " +
                       database.convertExcelTypeToSql(plan.types[i]) + ", ";

            // 2. 加入内部自增行序列主键，供后续预览按原行序读取。
            sql += database.quoteIdentifier(plan.row_column) + " BIGINT UNSIGNED NOT NULL AUTO_INCREMENT PRIMARY KEY) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4";
            // MySQL DDL 会隐式提交，因此表名已先写入清单，失败时可按清单补偿删除。
            DBDeadline::Check(database.executeModify(sql), ErrorCode::DB_IMPORT_FAILED);
        }

        void InsertExcelRows(IDatabase &database, const chat2Data::WorksheetData &sheet, const ExcelImportPlan &plan, const std::string &table)
        {
            // 1. 准备用户列和内部行序列列，并生成参数化多行 INSERT 模板。
            std::vector<std::string> names;
            for (const auto &column : sheet.columns())
                names.push_back(column.name());
            names.push_back(plan.row_column);
            // QuoteColumns 负责按驱动方言引用标识符；单元格值不拼进 SQL，而通过 ? 绑定。
            const auto prefix = "INSERT INTO " + database.quoteIdentifier(table) + " (" + DBQueryUtils::QuoteColumns(database, names) + ") VALUES ";
            std::string placeholders = "(";
            for (std::size_t i = 1; i < names.size(); ++i)
                placeholders += "?,";
            placeholders += "?)";

            // 2. 执行当前批次并核对影响行数；成功后清空缓冲以复用模板。
            PreparedParams params;
            std::string sql = prefix;
            std::size_t bytes = 0;
            unsigned rows = 0;
            const auto flush = [&]
            {
                if (rows == 0)
                    return;
                // 单批写入使用 PreparedParams 绑定；驱动错误或影响行数不符即中止整批导入。
                const auto result = database.executeModify(sql, params);
                DBDeadline::Check(result, ErrorCode::DB_IMPORT_FAILED);
                if (result.affectedRows != rows)
                    throw Chat2DataException(ErrorCode::DB_IMPORT_FAILED);
                sql = prefix;
                params.clear();
                rows = 0;
                bytes = 0;
            };

            // 3. 逐行转换并绑定参数，追加原始行序；达到任一批次限制时先执行当前批。
            std::int64_t ordinal = 0;
            for (const auto &row : sheet.rows())
            {
                std::size_t row_bytes = 0;
                for (const auto &cell : row.cells())
                    row_bytes += cell.value().size();
                if (rows == 100 || params.size() + names.size() > 60000 || bytes + row_bytes > kInsertBytes)
                    flush();
                if (rows++ != 0)
                    sql += ',';
                sql += placeholders;
                for (int i = 0; i < row.cells_size(); ++i)
                    // 用导入计划中的最终列类型转换，计划已保证失败时可退回 TEXT。
                    params.push_back(Convert(row.cells(i), plan.types[i]).value());
                params.push_back(++ordinal);
                bytes += row_bytes;
            }

            // 4. 执行最后不足一批的剩余数据。
            flush();
        }
    }

    // SQLite 清单保存 MySQL DDL 的持久化进度。
    namespace
    {
        void Require(int result, int expected = SQLITE_OK)
        {
            if (result != expected)
                throw Chat2DataException(ErrorCode::DB_CLEANUP_FAILED);
        }

        void Execute(sqlite3 *database, const char *sql)
        {
            Require(sqlite3_exec(database, sql, nullptr, nullptr, nullptr));
        }

        class Statement
        {
        public:
            Statement(sqlite3 *database, const char *sql) : _statement(nullptr, sqlite3_finalize)
            {
                sqlite3_stmt *raw = nullptr;
                const auto result = sqlite3_prepare_v2(database, sql, -1, &raw, nullptr);
                _statement.reset(raw);
                Require(result);
            }

            void Text(int index, const std::string &value)
            {
                Require(sqlite3_bind_text(_statement.get(), index, value.data(), value.size(), SQLITE_TRANSIENT));
            }

            void Number(int index, std::int64_t value)
            {
                Require(sqlite3_bind_int64(_statement.get(), index, value));
            }

            std::string Text(int index) const
            {
                const auto *text = reinterpret_cast<const char *>(sqlite3_column_text(_statement.get(), index));
                const auto length = sqlite3_column_bytes(_statement.get(), index);
                return {text, static_cast<std::size_t>(length)};
            }

            std::int64_t Number(int index) const { return sqlite3_column_int64(_statement.get(), index); }

            bool Next()
            {
                const auto result = sqlite3_step(_statement.get());
                if (result == SQLITE_ROW)
                    return true;
                Require(result, SQLITE_DONE);
                return false;
            }

            void Done() { Require(sqlite3_step(_statement.get()), SQLITE_DONE); }

        private:
            std::unique_ptr<sqlite3_stmt, int (*)(sqlite3_stmt *)> _statement;
        };
    }

    DBManifest::DBManifest(const std::filesystem::path &directory) : _database(nullptr, sqlite3_close)
    {
        if (std::filesystem::create_directories(directory))
            std::filesystem::permissions(directory, std::filesystem::perms::owner_all);
        const auto lock_path = directory / "owner.lock";
        const int fd = open(lock_path.c_str(), O_CREAT | O_CLOEXEC | O_RDWR | O_NOFOLLOW, 0600);
        if (fd < 0)
            throw Chat2DataException(ErrorCode::DB_SERVER_CONFIG_INVALID);

        try
        {
            // 清单和副本目录由首阶段的单个节点独占。
            if (flock(fd, LOCK_EX | LOCK_NB) != 0)
                throw Chat2DataException(ErrorCode::DB_SERVER_CONFIG_INVALID);
            sqlite3 *raw = nullptr;
            const auto result = sqlite3_open_v2((directory / "excel-manifest.db").c_str(), &raw,
                                                SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
            _database.reset(raw);
            Require(result);
            // 清单先于 MySQL 建表落盘，并用外键维护批次与工作表的一致性。
            Execute(raw, "PRAGMA foreign_keys=ON");
            Execute(raw, "PRAGMA synchronous=FULL");
            Execute(raw, "CREATE TABLE IF NOT EXISTS batch("
                         "file TEXT NOT NULL, source TEXT NOT NULL, user TEXT NOT NULL, state INTEGER NOT NULL,"
                         "PRIMARY KEY(file, source))");
            Execute(raw, "CREATE TABLE IF NOT EXISTS sheet("
                         "file TEXT NOT NULL, source TEXT NOT NULL, position INTEGER NOT NULL, worksheet TEXT NOT NULL,"
                         "name TEXT NOT NULL UNIQUE, row_column TEXT NOT NULL, rows INTEGER NOT NULL, "
                         "dropped INTEGER NOT NULL DEFAULT 0, PRIMARY KEY(file, source, position),"
                         "FOREIGN KEY(file, source) REFERENCES batch(file, source))");
            _lock_fd = fd;
        }
        catch (...)
        {
            close(fd);
            throw;
        }
    }

    DBManifest::~DBManifest()
    {
        _database.reset();
        close(_lock_fd);
    }

    ExcelBatch DBManifest::Read(std::string file, std::string source, std::string user, ExcelBatch::State state)
    {
        Statement sheets(_database.get(), "SELECT worksheet, name, row_column, rows, dropped FROM sheet "
                                          "WHERE file=? AND source=? ORDER BY position");
        sheets.Text(1, file);
        sheets.Text(2, source);
        ExcelBatch batch{std::move(file), std::move(source), std::move(user), state, {}};
        while (sheets.Next())
            batch.sheets.push_back({sheets.Text(0), sheets.Text(1), sheets.Text(2),
                                    static_cast<std::uint64_t>(sheets.Number(3)), sheets.Number(4) != 0});
        return batch;
    }

    std::optional<ExcelBatch> DBManifest::Find(const std::string &file, const std::string &source)
    {
        const std::lock_guard lock(_mutex);
        Statement row(_database.get(), "SELECT user, state FROM batch WHERE file=? AND source=?");
        row.Text(1, file);
        row.Text(2, source);
        if (!row.Next())
            return std::nullopt;
        return Read(file, source, row.Text(0), static_cast<ExcelBatch::State>(row.Number(1)));
    }

    std::vector<std::pair<std::string, std::string>> DBManifest::Pending(bool include_completed)
    {
        const std::lock_guard lock(_mutex);
        Statement rows(_database.get(), "SELECT file, source FROM batch WHERE state<>? AND (? OR state<>?)");
        rows.Number(1, static_cast<int>(ExcelBatch::State::Cleaned));
        rows.Number(2, include_completed);
        rows.Number(3, static_cast<int>(ExcelBatch::State::Complete));
        std::vector<std::pair<std::string, std::string>> batches;
        while (rows.Next())
            batches.emplace_back(rows.Text(0), rows.Text(1));
        return batches;
    }

    // 添加批次和工作表记录，建表前原子登记整组工作表，也可登记仅封存的批次
    void DBManifest::Add(const ExcelBatch &batch)
    {
        const std::lock_guard lock(_mutex);
        auto *database = _database.get();
        Execute(database, "BEGIN IMMEDIATE");
        try
        {
            Statement row(database, "INSERT INTO batch(file, source, user, state) VALUES(?,?,?,?)");
            row.Text(1, batch.file);
            row.Text(2, batch.source);
            row.Text(3, batch.user);
            row.Number(4, static_cast<int>(batch.state));
            row.Done();

            std::int64_t position = 0;
            for (const auto &sheet : batch.sheets)
            {
                Statement record(database, "INSERT INTO sheet(file, source, position, worksheet, name, row_column, rows) VALUES(?,?,?,?,?,?,?)");
                record.Text(1, batch.file);
                record.Text(2, batch.source);
                record.Number(3, position++);
                record.Text(4, sheet.worksheet);
                record.Text(5, sheet.table);
                record.Text(6, sheet.row_column);
                record.Number(7, sheet.rows);
                record.Done();
            }
            Execute(database, "COMMIT");
        }
        catch (...)
        {
            sqlite3_exec(database, "ROLLBACK", nullptr, nullptr, nullptr);
            throw;
        }
    }

    // 更新批次状态，清理前先封存，清理后标记终态
    void DBManifest::SetState(const ExcelBatch &batch, ExcelBatch::State state)
    {
        const std::lock_guard lock(_mutex);
        Statement row(_database.get(), "UPDATE batch SET state=? WHERE file=? AND source=?");
        row.Number(1, static_cast<int>(state));
        row.Text(2, batch.file);
        row.Text(3, batch.source);
        row.Done();
    }

    // 标记工作表为已删除
    void DBManifest::MarkDropped(const ExcelBatch &batch, const std::string &table)
    {
        const std::lock_guard lock(_mutex);
        Statement row(_database.get(), "UPDATE sheet SET dropped=1 WHERE file=? AND source=? AND name=?");
        row.Text(1, batch.file);
        row.Text(2, batch.source);
        row.Text(3, table);
        row.Done();
    }

    bool DBManifest::IsTableName(std::string_view table)
    {
        const std::string_view prefix(kTablePrefix);
        const auto suffix = table.substr(std::min(table.size(), prefix.size()));
        const auto separator = suffix.find('_');
        return table.substr(0, prefix.size()) == prefix && separator == 32 && suffix.size() > separator + 1 &&
               std::all_of(suffix.begin(), suffix.begin() + separator, [](char ch)
                           { return Utils::IsAsciiDigit(ch) || (ch >= 'a' && ch <= 'f'); }) &&
               std::all_of(suffix.begin() + separator + 1, suffix.end(), Utils::IsAsciiDigit);
    }

    void DBBusiness::ReleaseExcelSession(const std::string &user, const std::string &file, const std::string &chat)
    {
        // 与 Excel 读写保持相同的加锁顺序，同一会话可能修改过多张工作表。
        const auto lock = FileLock(file);
        const std::lock_guard guard(*lock);
        auto connection = ExcelConnection();
        ReleaseCopies(*connection, [&](const DBResourceKey &key)
                      { return key.user == user && key.file == file && key.chat == chat; });
    }

    void DBBusiness::Cleanup(const ExcelBatch &batch, DBConnMgr::Connection &connection)
    {
        // 1. 已清理批次幂等返回；否则先封存批次，阻止同一原件批次再次导入。
        if (batch.state == ExcelState::Cleaned)
            return;
        // Sealed 是清理过程的持久化屏障，确保清理失败后也不会接受迟到的导入。
        _manifest.SetState(batch, ExcelState::Sealed);

        // 2. 释放该文件、原件批次和用户范围内的聊天工作副本。
        ReleaseCopies(connection, [&](const DBResourceKey &key)
                      { return key.file == batch.file && key.source == batch.source && key.user == batch.user; });

        // 3. 逐张删除正式动态表并持久记录进度；失败时保留未完成项供后续重试。
        for (const auto &sheet : batch.sheets)
        {
            if (sheet.dropped)
                continue;
            try
            {
                // 只把清单中登记的物理表名交给受限的内部清表依赖。
                _files.drop_excel_table(sheet.table);
            }
            catch (const std::exception &)
            {
                WRN("Excel 批次清理失败，文件 ID {}，表 {}", batch.file, sheet.table);
                throw Chat2DataException(ErrorCode::DB_CLEANUP_FAILED);
            }
            // 删除成功后逐表落盘进度，重试时不会重复依赖内存中的循环位置。
            _manifest.MarkDropped(batch, sheet.table);
        }

        // 4. 副本和全部动态表都清理成功后，将批次标记为终态。
        _manifest.SetState(batch, ExcelState::Cleaned);
        INF("Excel 批次资源已清理，文件 ID {}，工作表数量 {}", batch.file, batch.sheets.size());
    }

    std::vector<ExcelSheetRecord> DBBusiness::ImportExcel(const DBContext &context, const std::string &source, const google::protobuf::RepeatedPtrField<chat2Data::WorksheetData> &sheets)
    {
        // 1. 校验整批请求并加文件级锁，避免导入、删除和重试操作并发。
        if (sheets.empty() || !Utils::IsCompleteFastDfsId(source))
            throw Chat2DataException(ErrorCode::DB_INVALID_INPUT);
        // FileLock 同时串行化同一文件的导入、清理及恢复；不等待已有操作，冲突时快速返回 busy。
        const auto lock = FileLock(context.file);
        const std::unique_lock guard(*lock, std::try_to_lock);
        if (!guard)
            throw Chat2DataException(ErrorCode::DB_IMPORT_BUSY);

        // 2. 核对用户归属、原件批次和文件状态；已完成的同批重试复用原映射。清单识别数据库侧已创建的批次，文件元数据确认当前请求仍对应已登记的原件。
        const auto existing = _manifest.Find(context.file, source);
        const auto file = ReadFile(context.file);
        if ((existing && existing->user != context.user) || (file && file->info.userId != context.user))
            throw Chat2DataException(ErrorCode::DB_FILE_UNAVAILABLE);
        if (existing && (existing->state == ExcelState::Sealed || existing->state == ExcelState::Cleaned))
            throw Chat2DataException(ErrorCode::DB_IMPORT_SEALED);
        if (!file || !SameSource(*file, source))
            throw Chat2DataException(ErrorCode::DB_FILE_UNAVAILABLE);
        if (existing)
        {
            if (existing->state == ExcelState::Complete && (file->info.status == "ready" || file->info.status == "uploading"))
                return existing->sheets;
            throw Chat2DataException(existing->state == ExcelState::Creating ? ErrorCode::DB_IMPORT_BUSY : ErrorCode::DB_FILE_UNAVAILABLE);
        }
        if (file->info.status != "uploading")
            throw Chat2DataException(ErrorCode::DB_FILE_UNAVAILABLE);

        // 3. 为所有工作表预先校验结构和数据类型，并分配本批次唯一的实际表名。
        ExcelBatch batch{context.file, source, context.user, ExcelState::Creating, {}};
        const auto prefix = std::string(DBManifest::kTablePrefix) + Utils::GenerateSecureId() + "_";
        std::set<std::string> names;
        std::vector<ExcelImportPlan> plans;
        for (const auto &sheet : sheets)
        {
            if (!names.insert(sheet.name()).second)
                throw Chat2DataException(ErrorCode::DB_INVALID_INPUT);
            // 每个工作表先独立生成类型计划，之后建表和参数转换共用同一结果，最后生成的表名为"prefix + 32 位随机 hex + "_" + 递增序号"
            auto &plan = plans.emplace_back(PlanExcelSheet(sheet));
            batch.sheets.push_back({sheet.name(), prefix + std::to_string(plans.size()), plan.row_column, static_cast<std::uint64_t>(sheet.rows_size()), false});
        }

        // 4. 确认映射响应大小在预算内，并检查所分配的表名尚未被占用。
        std::size_t response_bytes = context.request.size() + 16;
        for (const auto &sheet : batch.sheets)
            response_bytes += sheet.worksheet.size() + sheet.table.size() + 20;
        if (response_bytes > _limits.response_bytes)
            throw Chat2DataException(ErrorCode::DB_RESULT_LIMIT);

        auto connection = ExcelConnection();
        auto &database = *connection->database;
        // 先从目标库读取实际表清单，避免随机生成的批次表名覆盖既有表。
        const auto tables = database.listTables();
        DBDeadline::Check(tables, ErrorCode::DB_IMPORT_FAILED);
        for (const auto &sheet : batch.sheets)
        {
            if (std::find(tables.value.begin(), tables.value.end(), sheet.table) != tables.value.end())
                throw Chat2DataException(ErrorCode::DB_IMPORT_FAILED);
        }

        // 5. 先持久化整批表名，再创建所有工作表；建表后以同一事务写入全部数据。先登记是因为 MySQL CREATE TABLE 可能隐式提交，不能依赖数据事务回滚 DDL。
        _manifest.Add(batch);
        bool transaction = false;
        try
        {
            for (int i = 0; i < sheets.size(); ++i)
                CreateExcelSheet(database, sheets[i], plans[i], batch.sheets[i].table);
            // 事务仅包住行数据写入；全部表先建好，之后才开始可回滚的数据阶段。
            DBDeadline::Check(database.beginTransaction(), ErrorCode::DB_IMPORT_FAILED);
            transaction = true;
            for (int i = 0; i < sheets.size(); ++i)
                InsertExcelRows(database, sheets[i], plans[i], batch.sheets[i].table);
            // 只有整批数据提交成功，清单才标记 Complete，允许文件服务取得并保存映射。
            DBDeadline::Check(database.commit(), ErrorCode::DB_IMPORT_FAILED);
            transaction = false;
            // 数据已提交后才发布 Complete，避免重试把未完整写入的表当成成功结果返回。
            _manifest.SetState(batch, ExcelState::Complete);
        }
        catch (...)
        {
            // 6. 失败时回滚尚未提交的数据，并按清单补偿删除已创建的表。
            WRN("Excel 导入中断，按清单补偿，请求 ID {}，文件 ID {}", context.request, batch.file);
            if (transaction && !database.rollback())
                ERR("Excel 导入事务回滚失败，请求 ID {}，文件 ID {}", context.request, batch.file);
            Cleanup(batch, *connection);
            throw;
        }
        INF("Excel 导入完成，请求 ID {}，文件 ID {}，工作表数量 {}", context.request, batch.file, batch.sheets.size());
        return batch.sheets;
    }

    // 删除 Excel 导入的动态表和工作副本，释放资源并标记清单终态
    void DBBusiness::DropExcel(const DBContext &context, const std::string &source)
    {
        // 1. 校验原件 ID 并获取文件级锁，与导入及其他清理请求串行。
        if (!Utils::IsCompleteFastDfsId(source))
            throw Chat2DataException(ErrorCode::DB_INVALID_INPUT);
        const auto lock = FileLock(context.file);
        const std::unique_lock guard(*lock, std::try_to_lock);
        if (!guard)
            throw Chat2DataException(ErrorCode::DB_IMPORT_BUSY);

        // 2. 读取文件与批次记录，核验用户归属和原件批次，避免跨用户或错批次清理。清理目标由原件 ID 精确定位，不能只按可复用的业务文件 ID 推断。
        const auto file = ReadFile(context.file);
        auto batch = _manifest.Find(context.file, source);
        if ((file && file->info.userId != context.user) || (batch && batch->user != context.user))
            throw Chat2DataException(ErrorCode::DB_FILE_UNAVAILABLE);

        // 3. 清理请求若先于导入到达，登记已清理批次，阻止迟到的导入重新建表。
        if (!batch)
        {
            if (!file || !SameSource(*file, source) || (file->info.status != "uploading" && file->info.status != "deleting"))
                throw Chat2DataException(ErrorCode::DB_FILE_UNAVAILABLE);
            if (!file->tables.empty())
                throw Chat2DataException(ErrorCode::DB_CLEANUP_FAILED);
            // 清理先于导入到达时也要封存该批，避免迟到请求再次建表。
            // 写入终态 tombstone，令稍后到达的同批 ImportExcel 被拒绝。
            _manifest.Add({context.file, source, context.user, ExcelState::Cleaned, {}});
            return;
        }
        if (file && SameSource(*file, source) && file->info.status == "ready")
            throw Chat2DataException(ErrorCode::DB_FILE_UNAVAILABLE);

        // 4. 对已登记批次执行统一清理：先释放工作副本，再删除动态表。
        auto connection = ExcelConnection();
        Cleanup(*batch, *connection);
    }

    // 进程恢复后清理遗留资源
    void DBBusiness::Recover()
    {
        _connections.RecoverCopies();
        RetryExcelCleanup(true);
    }

    void DBBusiness::RetryExcelCleanup(bool include_completed)
    {
        // 1. 枚举持久化清单中的待处理批次；每个文件单独加锁，跳过当前正在操作的文件。
        for (const auto &[file_id, source] : _manifest.Pending(include_completed))
        {
            // 快照仅提供候选项；加锁之后仍需 Find 重新读取当前状态。
            const auto lock = FileLock(file_id);
            const std::unique_lock guard(*lock, std::try_to_lock);
            if (!guard)
                continue;
            try
            {
                // 2. 加锁后重新读取最新批次状态，跳过不存在或已完成清理的记录。
                auto batch = _manifest.Find(file_id, source);
                if (!batch || batch->state == ExcelState::Cleaned)
                    continue;
                const auto file = ReadFile(batch->file);
                if (file && file->info.userId == batch->user && SameSource(*file, batch->source))
                {
                    // 3. 文件仍在上传或已就绪时保留完整批次，避免误清理有效导入。
                    if (batch->state == ExcelState::Complete &&
                        (file->info.status == "ready" || file->info.status == "uploading"))
                        continue;
                    if (file->info.status == "ready")
                    {
                        WRN("Excel 就绪文件的批次清单待核对，文件 ID {}", batch->file);
                        continue;
                    }
                }

                // 4. 对确认可回收的批次执行统一清理；异常时保留清单以便后续周期重试。重取默认连接而非使用已结束请求的连接句柄，保证恢复路径使用统一资源管理。
                auto connection = ExcelConnection();
                Cleanup(*batch, *connection);
            }
            catch (const std::exception &)
            {
                WRN("Excel 批次恢复待重试，文件 ID {}", file_id);
            }
        }
    }
}

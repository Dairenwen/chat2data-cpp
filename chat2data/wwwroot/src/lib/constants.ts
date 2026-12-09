// 集中定义可调常量。
export const storageKey = { session: "chat2data.session", theme: "chat2data.theme", dbConnection: "chat2data.dbConnection" } as const

// 验证码重发冷却与连续输错上限（前端处理）。
export const resendCooldownMs = 60_000
export const codeAttemptLimit = 5

// 网关二进制上传统一限制为 10 MB，Excel 使用 .xlsx，SQLite 使用 .db。
export const uploadMaxBytes = 10 * 1024 * 1024
export const excelExt = "xlsx"
export const sqliteExt = "db"

// AI 服务开放后统一启用会话入口，文件与数据库操作独立可用。
export const aiEnabled = false

// 当前标签页仅保留连接句柄和显示名，按登录会话及聊天会话隔离。
import type { DatabaseConfig, MySqlConfig } from "../api/db"
import { create } from "zustand"
import type { ConnectedInfo } from "../components/DbConnectForm"
import { storageKey } from "../lib/constants"
import { useApp } from "./app"
import { toast } from "./toast"

export type DbOperation = "connect" | "disconnect" | null
type DbState = {
  connections: ConnectedInfo[]
  operation: DbOperation
  setConnection: (connection: ConnectedInfo | null, chatId?: string) => void
  setOperation: (operation: DbOperation) => void
}

function restore(): ConnectedInfo[] {
  const stored = sessionStorage.getItem(storageKey.dbConnection)
  if (stored) {
    const saved = JSON.parse(stored)
    if (saved.sessionId === useApp.getState().sessionId && Array.isArray(saved.connections)) return saved.connections
    sessionStorage.removeItem(storageKey.dbConnection)
  }
  return []
}

export const useDb = create<DbState>((set, get) => ({
  connections: restore(),
  operation: null,
  setOperation: operation => set({ operation }),
  setConnection: (connection, chatId = connection?.chatId) => {
    const connections = chatId ? get().connections.filter(item => item.chatId !== chatId) : []
    if (connection) connections.unshift(connection)
    if (connections.length) {
      const sessionId = useApp.getState().sessionId
      sessionStorage.setItem(storageKey.dbConnection, JSON.stringify({ sessionId, connections }))
    } else sessionStorage.removeItem(storageKey.dbConnection)
    set({ connections })
  },
}))

// 按账号和会话记住数据源。密码只用于当前连接请求。
type SavedSource =
  | ({ type: "MySQL"; requiresPassword: boolean } & Omit<MySqlConfig, "password">)
  | { type: "SQLite"; fileId: string; readonly: boolean }

function lastKey() {
  return `chat2data.lastDb.${useApp.getState().user!.userId}`
}

export function lastDbChat() {
  const id = localStorage.getItem(lastKey())
  return id && readSource(id) ? id : null
}

export function markLastDb(chatId: string) {
  localStorage.setItem(lastKey(), chatId)
}

export function clearLastDb(chatId: string) {
  if (localStorage.getItem(lastKey()) === chatId) localStorage.removeItem(lastKey())
}

function sourceKey(chatId: string) {
  return `chat2data.source.${useApp.getState().user!.userId}.${chatId}`
}

export function readSource(chatId: string): SavedSource | undefined {
  try {
    const value = JSON.parse(localStorage.getItem(sourceKey(chatId)) ?? "null")
    if (value?.type === "SQLite" && typeof value.fileId === "string" && typeof value.readonly === "boolean") return value
    if (value?.type === "MySQL" && typeof value.host === "string" && typeof value.name === "string" &&
        typeof value.username === "string" && typeof value.charset === "string" && Number.isInteger(value.port) &&
        typeof value.requiresPassword === "boolean") return value
  } catch { /* 无法读取旧配置时重新选择 */ }
}

export function rememberSource(chatId: string, database: DatabaseConfig) {
  let source: SavedSource
  if (database.type === "SQLite") source = { type: "SQLite", ...database.SQLite }
  else {
    const { host, port, name, username, charset, password } = database.MySQL
    source = { type: "MySQL", host, port, name, username, charset, requiresPassword: !!password }
  }
  try {
    localStorage.setItem(sourceKey(chatId), JSON.stringify(source))
  } catch {
    toast.info("浏览器无法保存连接信息，下次打开会话时需要重新选择数据库。")
  }
  return source
}

export function forgetSource(chatId: string) {
  clearLastDb(chatId)
  localStorage.removeItem(sourceKey(chatId))
  const state = useDb.getState()
  const connection = state.connections.find(item => item.chatId === chatId)
  if (connection) state.setConnection(null, chatId)
  return connection?.connectionId
}

// 在当前标签页恢复同一登录会话的连接信息，密码留在连接表单中。
import { create } from "zustand"
import type { ConnectedInfo } from "../components/DbConnectForm"
import { storageKey } from "../lib/constants"
import { useApp } from "./app"

export type DbOperation = "connect" | "disconnect" | null

type DbState = {
  connection: ConnectedInfo | null
  operation: DbOperation
  setConnection: (connection: ConnectedInfo | null) => void
  setOperation: (operation: DbOperation) => void
}

type SavedConnection = { sessionId: string | null; connection: ConnectedInfo }

function restoreConnection() {
  const stored = sessionStorage.getItem(storageKey.dbConnection)
  if (!stored) return null
  const saved = JSON.parse(stored) as SavedConnection
  if (saved.sessionId === useApp.getState().sessionId) return saved.connection
  sessionStorage.removeItem(storageKey.dbConnection)
  return null
}

export const useDb = create<DbState>((set) => ({
  connection: restoreConnection(),
  operation: null,
  setOperation: (operation) => set({ operation }),
  setConnection: (connection) => {
    if (connection) {
      const { connectionId, type, label } = connection
      const saved: SavedConnection = { sessionId: useApp.getState().sessionId, connection: { connectionId, type, label } }
      sessionStorage.setItem(storageKey.dbConnection, JSON.stringify(saved))
    } else {
      sessionStorage.removeItem(storageKey.dbConnection)
    }
    set({ connection })
  },
}))

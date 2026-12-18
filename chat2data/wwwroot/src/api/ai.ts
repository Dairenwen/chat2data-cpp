// AI 接口：字段以接口设计 1.5 节为准；流式消息见 stream.ts。
import { request } from "./client"

export const sessionTypes = { excel: "excel", db: "db", plain: "plain" } as const
export type SessionType = (typeof sessionTypes)[keyof typeof sessionTypes]

export type ModelItem = { modelConfigId: string; modelName: string; modelDesc: string }
export type CreatedSession = { chatSessionId: string; modelConfigId: string; modelName: string }

export type ChatSession = {
  sessionType: SessionType
  chatSessionId: string
  modelName: string
  title: string
  createdAt: number
  updatedAt: number
  messageCount: number
  firstUserMessageContent: string
}

export type ToolActivity = {
  id: string
  toolName: string
  description: string
  status: "running" | "succeeded" | "failed" | "unknown"
  result?: string
  durationMs?: number
}

export type AnalysisResult = { charts: unknown[] }
export type HistoryMessage = { modelName?: string; analysisResult?: AnalysisResult; id: string; role: string; content: string; timestamp: number; toolActivities?: ToolActivity[] }
export type ChatHistory = {
  modelConfigId?: string
  messageList: HistoryMessage[]
  fileId?: string
  sessionType?: string
  dbConnectionInfo?: string
}

export const ai = {
  async models() {
    const data = await request<{ modelList: ModelItem[] }>("/api/ai/models")
    return data?.modelList ?? []
  },
  createSession: (modelConfigId: string, sessionType: SessionType, title?: string) =>
    request<CreatedSession>("/api/ai/session/create", { body: { modelConfigId, sessionType, title } }),
  async sessions() {
    const data = await request<{ chatSessionLists: ChatSession[] }>("/api/ai/chatSessionLists")
    return data?.chatSessionLists ?? []
  },
  history: (chatSessionId: string, signal?: AbortSignal) => request<ChatHistory>("/api/ai/history", { signal, body: { chatSessionId } }),
  deleteSession: (chatSessionId: string) => request("/api/ai/delete", { body: { chatSessionId } }),
}

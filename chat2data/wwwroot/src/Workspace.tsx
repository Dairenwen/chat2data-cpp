// 页面分发：按路由渲染对应页面。
import { AssistantChat } from "./components/AssistantChat"
import { useAssistantSession } from "./hooks/useAssistantSession"
import { DbPage } from "./pages/DbPage"
import { ExcelPage } from "./pages/ExcelPage"
import { FilesPage } from "./pages/FilesPage"
import { HistoryPage } from "./pages/HistoryPage"
import { ProfilePage } from "./pages/ProfilePage"
import type { Route } from "./lib/router"

// 普通对话复用模型选择和消息列表，发送时携带会话 ID、模型配置 ID 和正文。
function PlainChat() {
  const assistant = useAssistantSession({ type: "plain" })
  return (
    <div className="flex h-full min-h-0 w-full flex-col">
      <AssistantChat assistant={assistant} kind="plain"
        onCreate={() => void assistant.createSession()} onSend={(text) => assistant.send(text)} />
    </div>
  )
}

export function Workspace({ route, onLogout }: { route: Route; onLogout: () => void }) {
  switch (route) {
    case "plain": return <PlainChat />
    case "excel": return <ExcelPage />
    case "db": return <DbPage key={location.hash} />
    case "files": return <FilesPage />
    case "history": return <HistoryPage />
    case "profile": return <ProfilePage onLogout={onLogout} />
  }
}

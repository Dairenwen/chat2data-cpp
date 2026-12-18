// 历史会话：按今天、昨天、近 7 天、更早分组，带搜索；悬停显示删除，删除需二次确认。
import { aiEnabled } from "../lib/constants"
import { DeleteSessionDialog } from "../components/DeleteSessionDialog"
import { useQuery } from "@tanstack/react-query"
import { Search, Trash2 } from "lucide-react"
import { useMemo, useState } from "react"
import { ai } from "../api/ai"
import type { ChatSession } from "../api/ai"
import { PageLayout } from "../components/PageLayout"
import { Badge, Button, EmptyState, ErrorState, Input, ListSkeleton } from "../components/ui"
import { navigate } from "../lib/router"
import { dateGroup, dateGroups, formatDateTime } from "../lib/utils"

const typeLabel: Record<string, string> = { excel: "Excel", db: "DB", plain: "普通对话" }

export function HistoryPage() {
  const [search, setSearch] = useState("")
  const [removing, setRemoving] = useState<ChatSession | null>(null)
  const list = useQuery({ queryKey: ["chatSessions"], queryFn: ai.sessions, enabled: aiEnabled })

  const groups = useMemo(() => {
    const keyword = search.trim().toLowerCase()
    const sorted = [...(list.data ?? [])]
      .filter((item) => !keyword || `${item.title} ${item.firstUserMessageContent}`.toLowerCase().includes(keyword))
      .sort((a, b) => b.updatedAt - a.updatedAt)
    return dateGroups
      .map((name) => ({ name, items: sorted.filter((item) => dateGroup(item.updatedAt) === name) }))
      .filter((group) => group.items.length)
  }, [list.data, search])

  if (!aiEnabled) return <PageLayout title="历史会话"><EmptyState title="AI 会话待开放" hint="文件上传、预览和数据库连接已可使用。" /></PageLayout>

  return (
    <PageLayout title="历史会话" className="grid gap-6">
        <div className="relative max-w-lg">
          <Search className="pointer-events-none absolute top-2.5 left-2.5 size-4 text-muted-foreground" aria-hidden="true" />
          <Input aria-label="搜索会话" placeholder="搜索会话标题" className="pl-8" value={search} onChange={(event) => setSearch(event.target.value)} />
        </div>

        {list.isPending ? <ListSkeleton /> : list.isError ? (
          <ErrorState error={list.error} onRetry={() => void list.refetch()} />
        ) : !list.data.length ? (
          <EmptyState title="还没有历史会话" hint="新建的会话会显示在这里。" />
        ) : !groups.length ? (
          <EmptyState title="没有匹配的会话" hint="换一个关键词试试。" />
        ) : groups.map((group) => (
          <section key={group.name} aria-label={group.name} className="grid gap-1">
            <h2 className="px-1 text-xs text-muted-foreground">{group.name}</h2>
            {group.items.map((item) => {
              // 会话标题默认取第一条消息的前 20 个字。
              const title = (item.title || item.firstUserMessageContent || "新会话").slice(0, 20)
              const type = item.sessionType
              return (
                <div key={item.chatSessionId} className="group relative rounded-xl transition-ui hover:bg-card">
                  <button
                    onClick={() => navigate(type, { open: item.chatSessionId })}
                    className="grid w-full gap-1 px-4 py-4 pr-14 text-left"
                  >
                    <span className="flex items-center gap-2">
                      <span className="min-w-0 truncate text-sm" title={title}>{title}</span>
                      {type && typeLabel[type] && <Badge>{typeLabel[type]}</Badge>}
                    </span>
                    <span className="flex flex-wrap gap-x-3 text-xs text-muted-foreground">
                      <span>{formatDateTime(item.updatedAt)}</span>
                      <span>{item.messageCount} 条消息</span>
                      {item.modelName && <span>{item.modelName}</span>}
                    </span>
                  </button>
                  <Button
                    variant="ghost"
                    size="icon"
                    aria-label={`删除会话 ${title}`}
                    title="删除"
                    className="absolute top-1/2 right-1 -translate-y-1/2 opacity-100 md:opacity-0 focus-visible:opacity-100 group-hover:opacity-100"
                    onClick={() => setRemoving(item)}
                  >
                    <Trash2 />
                  </Button>
                </div>
              )
            })}
          </section>
        ))}

      <DeleteSessionDialog removing={removing} setRemoving={setRemoving} />
    </PageLayout>
  )
}

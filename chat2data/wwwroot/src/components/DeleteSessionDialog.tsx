import * as Dialog from "@radix-ui/react-dialog"
import { useMutation, useQueryClient } from "@tanstack/react-query"
import { ai, type ChatSession } from "../api/ai"
import { db, isConnectionUnavailable } from "../api/db"
import { forgetSource } from "../store/db"
import { errorMessage } from "../api/client"
import { navigate } from "../lib/router"
import { toast } from "../store/toast"
import { Button } from "./ui"

type Props = { removing: ChatSession | null; setRemoving: (item: ChatSession | null) => void }

export function DeleteSessionDialog({ removing, setRemoving }: Props) {
  const queryClient = useQueryClient()
  const remove = useMutation({
    mutationFn: (chatSessionId: string) => ai.deleteSession(chatSessionId),
    onSuccess: (_, id) => {
      if (removing?.sessionType === "db") {
        const connectionId = forgetSource(id)
        if (connectionId) void db.disconnect(connectionId).catch(error => {
          if (!isConnectionUnavailable(error)) toast.info("数据库连接未能立即关闭，将由服务端回收。")
        })
      }
      const current = new URLSearchParams(location.hash.split("?")[1])
      if (current.get("open") === id && removing) navigate(removing.sessionType)
      queryClient.setQueryData<ChatSession[]>(["chatSessions"], (items) => items?.filter((item) => item.chatSessionId !== id))
      toast.success("会话已删除。")
      setRemoving(null)
      void queryClient.invalidateQueries({ queryKey: ["chatSessions"] })
    },
    onError: (failure) => toast.error(errorMessage(failure)),
  })

  return (
    <Dialog.Root open={!!removing} onOpenChange={(value) => { if (!value && !remove.isPending) setRemoving(null) }}>
      <Dialog.Portal>
        <Dialog.Overlay className="fixed inset-0 z-50 bg-foreground/30" />
        <Dialog.Content className="fixed top-1/2 left-1/2 z-50 grid w-[min(420px,calc(100vw-2rem))] -translate-x-1/2 -translate-y-1/2 gap-4 rounded-dialog border bg-popover p-6 shadow-float">
          <Dialog.Title className="text-lg">删除会话</Dialog.Title>
          <Dialog.Description className="text-sm text-muted-foreground">确定删除「{removing?.title || removing?.firstUserMessageContent || "新会话"}」吗？删除后无法恢复。</Dialog.Description>
          <div className="flex justify-end gap-2">
            <Button variant="outline" disabled={remove.isPending} onClick={() => setRemoving(null)}>取消</Button>
            <Button variant="destructive" disabled={remove.isPending} onClick={() => removing && remove.mutate(removing.chatSessionId)}>
              {remove.isPending ? "删除中…" : "确认删除"}
            </Button>
          </div>
        </Dialog.Content>
      </Dialog.Portal>
    </Dialog.Root>
  )
}

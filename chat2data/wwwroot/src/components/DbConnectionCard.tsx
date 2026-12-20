// 连接信息卡片：已有连接时再次进入智能 DB 助手显示，不回显密码。
import { Database } from "lucide-react"
import type { DbOperation } from "../store/db"
import { Badge, Button } from "./ui"
import type { ConnectedInfo } from "./DbConnectForm"

type Props = { info: ConnectedInfo; operation: DbOperation; onUse: () => void; onSwitch?: () => void; onDisconnect: () => void }

export function DbConnectionCard({ info, operation, onUse, onSwitch, onDisconnect }: Props) {
  return (
    <section aria-label="当前数据库连接" className="surface flex w-full min-w-0 flex-wrap items-center gap-x-4 gap-y-3 px-4 py-3">
      <div className="flex min-w-0 flex-[1_1_14rem] items-center gap-3">
        <Database className="size-5 shrink-0 text-muted-foreground" strokeWidth={1.5} aria-hidden="true" />
        <div className="grid min-w-0 flex-1 gap-0.5">
          <div className="flex flex-wrap items-center gap-x-2 gap-y-1">
            <span className="text-sm font-medium">当前数据库连接</span>
            <Badge>{info.type}</Badge>
          </div>
          {info.type === "MySQL" && <p className="truncate text-sm text-muted-foreground" title={info.label}>{info.label}</p>}
        </div>
      </div>
      <div className="ml-auto flex min-w-0 flex-wrap justify-end gap-2">
        <Button size="sm" onClick={onUse} disabled={!!operation}>使用此连接</Button>
        {onSwitch && <Button size="sm" variant="outline" onClick={onSwitch} disabled={!!operation}>切换连接</Button>}
        <Button size="sm" variant="outline" onClick={onDisconnect} disabled={!!operation}>{operation === "disconnect" ? "断开中…" : "断开连接"}</Button>
      </div>
    </section>
  )
}

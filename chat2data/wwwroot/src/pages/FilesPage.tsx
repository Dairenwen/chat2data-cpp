// 文件列表与个人中心复用文件管理组件。
import { FileTable } from "../components/FileTable"
import { PageLayout } from "../components/PageLayout"

export function FilesPage() {
  return <PageLayout title="我的文件"><FileTable /></PageLayout>
}

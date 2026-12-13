#pragma once

#include "aiBusiness.hpp"

#include <atomic>
#include <brpc/stream.h>
#include <chrono>
#include <condition_variable>

namespace chat2data
{
    class AIServiceImpl final : public chat2Data::AIService, private brpc::StreamInputHandler
    {
    public:
        /**
         * @brief 构建 AI 的 RPC 实现。
         * @param business 在 RPC 服务整个生命周期内有效的业务对象。
         * @param reply_timeout 从握手完成开始计算的回复预算。
         */
        explicit AIServiceImpl(AIBusiness &business, std::chrono::milliseconds reply_timeout);
        // 停止监听后调用，等待在途回复和 brpc 关闭回调都结束
        void Drain();

        // 返回当前服务端可选模型的展示信息
        void GetModels(google::protobuf::RpcController *, const chat2Data::GetModelsRequest *,
                       chat2Data::GetModelsResponse *, google::protobuf::Closure *) override;
        // 为当前用户创建指定场景的聊天会话。
        void CreateSession(google::protobuf::RpcController *, const chat2Data::CreateChatSessionRequest *,
                           chat2Data::CreateChatSessionResponse *, google::protobuf::Closure *) override;
        // 返回当前用户的就绪会话列表。
        void GetSessions(google::protobuf::RpcController *, const chat2Data::GetSessionsRequest *,
                         chat2Data::GetSessionsResponse *, google::protobuf::Closure *) override;
        // 返回一条会话的可见消息、图表和数据关联。
        void GetSessionHistory(google::protobuf::RpcController *, const chat2Data::GetSessionHistoryRequest *,
                               chat2Data::GetSessionHistoryResponse *, google::protobuf::Closure *) override;
        // 清理指定聊天会话和持久化消息。
        void DeleteSession(google::protobuf::RpcController *, const chat2Data::DeleteSessionRequest *,
                           chat2Data::DeleteSessionResponse *, google::protobuf::Closure *) override;
        // 接受文件子服务发起的 Excel 关联请求。
        void UpdateSessionFile(google::protobuf::RpcController *, const chat2Data::UpdateSessionFileRequest *,
                               chat2Data::UpdateSessionFileResponse *, google::protobuf::Closure *) override;
        // 供文件删除流程清理同一文件关联的 AI 会话。
        void DeleteFileChatSessions(google::protobuf::RpcController *, const chat2Data::DeleteFileChatSessionsRequest *,
                                    chat2Data::DeleteFileChatSessionsResponse *, google::protobuf::Closure *) override;
        // 先完成握手，再以 brpc Stream 顺序发送一轮回复。
        void SendMessage(google::protobuf::RpcController *, const chat2Data::SendMessageRequest *,
                         chat2Data::SendMessageResponse *, google::protobuf::Closure *) override;

    private:
        struct StreamState
        {
            std::atomic<bool> closed{false}; // 关闭回调通知正在生成回复的请求结束后续操作
        };

        // 给客户端通过 Stream 发来消息 时用的。当前实现没有处理这些参数，并返回 0。
        int on_received_messages(brpc::StreamId, butil::IOBuf *const[], std::size_t) override;
        // 到达空闲时限时关闭连接
        void on_idle_timeout(brpc::StreamId) override;
        // 将关闭状态传给工作流程，再移除流引用
        void on_closed(brpc::StreamId id) override;

        AIBusiness &_business;
        std::chrono::milliseconds _reply_timeout;
        std::mutex _mutex;
        std::condition_variable _drained;
        std::unordered_map<brpc::StreamId, std::shared_ptr<StreamState>> _streams; // 记录当前正在处理的流，关闭时通知业务线程退出
        std::size_t _workers = 0;                                                  // 记录正在处理的握手完成的请求数
        bool _closing = false;
    };
}

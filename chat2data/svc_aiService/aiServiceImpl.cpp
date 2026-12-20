#include "aiServiceImpl.hpp"

#include "BreezeLog.hpp"
#include "errorHandler.hpp"
#include "utils.hpp"

#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <butil/iobuf.h>
#include <butil/time.h>
#include <cerrno>
#include <type_traits>

namespace chat2data
{
    namespace
    {
        using namespace chat2Data;

        void LogRpc(const char *method, const std::string &request_id, const std::string &chat_id, const std::string &file_id, ErrorCode code)
        {
            if (code == ErrorCode::SUCCESS)
                INF("AI RPC {} 完成，请求 ID {}，会话 ID {}，文件 ID {}，错误码 0", method, request_id, chat_id, file_id);
            else
                WRN("AI RPC {} 失败，请求 ID {}，会话 ID {}，文件 ID {}，错误码 {}", method, request_id, chat_id, file_id, static_cast<int>(code));
        }

        template <typename Response>
        void Report(Response &response, const std::string &request_id, ErrorCode code)
        {
            // 请求失败时丢弃业务层已填入的部分结果，再写入请求 ID 和错误信息。
            if (code != ErrorCode::SUCCESS)
                response.Clear();
            response.set_request_id(request_id);
            response.set_error_code(static_cast<int>(code));
            response.set_error_msg(code == ErrorCode::SUCCESS ? "" : error2String(code));
        }

        template <typename Request, typename Response, typename Work>
        void Reply(const char *method, const Request &request, Response &response, google::protobuf::Closure *done,
                   const std::string &chat_id, const std::string &file_id, Work work)
        {
            // 普通 RPC 在响应填完后由 ClosureGuard 统一通知 brpc
            brpc::ClosureGuard guard(done);
            ErrorCode code = ErrorCode::SUCCESS;
            try
            {
                work();
            }
            catch (const Chat2DataException &failure)
            {
                code = failure.Code();
            }
            catch (const std::exception &)
            {
                code = ErrorCode::AI_PERSISTENCE_FAILED;
            }
            Report(response, request.request_id(), code);
            LogRpc(method, request.request_id(), chat_id, file_id, code);
        }
    }

    using namespace chat2Data;

    AIServiceImpl::AIServiceImpl(AIBusiness &business, std::chrono::milliseconds reply_timeout)
        : _business(business), _reply_timeout(reply_timeout)
    {
    }

    void AIServiceImpl::GetModels(google::protobuf::RpcController *, const GetModelsRequest *request,
                                  GetModelsResponse *response, google::protobuf::Closure *done)
    {
        Reply("GetModels", *request, *response, done, {}, {},
              [&]
              { _business.GetModels(*response->mutable_result()); });
    }

    void AIServiceImpl::CreateSession(google::protobuf::RpcController *, const CreateChatSessionRequest *request,
                                      CreateChatSessionResponse *response, google::protobuf::Closure *done)
    {
        Reply("CreateSession", *request, *response, done, {}, {},
              [&]
              { _business.CreateSession(*request, *response->mutable_result()); });
    }

    void AIServiceImpl::GetSessions(google::protobuf::RpcController *, const GetSessionsRequest *request,
                                    GetSessionsResponse *response, google::protobuf::Closure *done)
    {
        Reply("GetSessions", *request, *response, done, {}, {},
              [&]
              { _business.GetSessions(request->user_id(), *response->mutable_result()); });
    }

    void AIServiceImpl::GetSessionHistory(google::protobuf::RpcController *, const GetSessionHistoryRequest *request,
                                          GetSessionHistoryResponse *response, google::protobuf::Closure *done)
    {
        Reply("GetSessionHistory", *request, *response, done, request->chat_session_id(), {},
              [&]
              { _business.GetHistory(*request, *response->mutable_result()); });
    }

    void AIServiceImpl::DeleteSession(google::protobuf::RpcController *, const DeleteSessionRequest *request,
                                      DeleteSessionResponse *response, google::protobuf::Closure *done)
    {
        Reply("DeleteSession", *request, *response, done, request->chat_session_id(), {},
              [&]
              { _business.DeleteSession(*request); });
    }

    void AIServiceImpl::UpdateSessionFile(google::protobuf::RpcController *, const UpdateSessionFileRequest *request,
                                          UpdateSessionFileResponse *response, google::protobuf::Closure *done)
    {
        Reply("UpdateSessionFile", *request, *response, done, request->chat_session_id(), request->file_id(),
              [&]
              { _business.BindFile(*request); });
    }

    void AIServiceImpl::DeleteFileChatSessions(google::protobuf::RpcController *, const DeleteFileChatSessionsRequest *request,
                                               DeleteFileChatSessionsResponse *response, google::protobuf::Closure *done)
    {
        Reply("DeleteFileChatSessions", *request, *response, done, {}, request->file_id(),
              [&]
              { _business.DeleteFileSessions(request->user_id(), request->file_id()); });
    }

    void AIServiceImpl::SendMessage(google::protobuf::RpcController *controller, const SendMessageRequest *request,
                                    SendMessageResponse *response, google::protobuf::Closure *done)
    {
        brpc::ClosureGuard guard(done);
        std::unique_ptr<AIBusiness::Turn> turn;
        const auto state = std::make_shared<StreamState>();
        const auto input = *request;
        const char *method = "SendMessage";
        const auto &file_id = input.excel().file_id();
        brpc::StreamId stream = brpc::INVALID_STREAM_ID;
        // 鉴权与会话操作权在握手前检查，失败沿用普通 RPC 响应。
        try
        {
            turn = _business.BeginTurn(input);
            brpc::StreamOptions options;
            // 设置流缓冲区上限，空闲超时由回调关闭流。
            options.handler = this;
            options.min_buf_size = 0;
            options.max_buf_size = 256 * 1024;
            options.idle_timeout_ms = _reply_timeout.count(); // 设置流空闲超时，单位毫秒
            std::lock_guard lock(_mutex);
            if (_closing)
                throw Chat2DataException(ErrorCode::AI_DEPENDENCY_FAILED);
            // 将rpc调用和brpc Stream进行关联，并取得Stream ID
            if (brpc::StreamAccept(&stream, *static_cast<brpc::Controller *>(controller), &options) != 0)
                throw Chat2DataException(ErrorCode::AI_INVALID_INPUT);
            // 分别登记流和业务处理，退出时等待两者各自收尾。
            _streams.emplace(stream, state);
            ++_workers;
        }
        catch (const Chat2DataException &failure)
        {
            Report(*response, input.request_id(), failure.Code());
            LogRpc(method, input.request_id(), input.chat_session_id(), file_id, failure.Code());
            return;
        }
        catch (const std::exception &)
        {
            Report(*response, input.request_id(), ErrorCode::AI_PERSISTENCE_FAILED);
            LogRpc(method, input.request_id(), input.chat_session_id(), file_id, ErrorCode::AI_PERSISTENCE_FAILED);
            return;
        }

        Report(*response, input.request_id(), ErrorCode::SUCCESS);
        guard.release()->Run();
        INF("AI RPC {} 握手完成，请求 ID {}，会话 ID {}", method, input.request_id(), input.chat_session_id());
        // 握手结束后只访问请求副本，等待有空间时重试当前帧。
        const auto deadline = std::chrono::steady_clock::now() + _reply_timeout;
        const auto due_time = butil::milliseconds_from_now(_reply_timeout.count());
        bool interrupted = false;
        const auto interrupt = [&]
        {
            // 流失效时沿用项目异常退出业务，并用本轮状态区分流中断和下游调用失败。
            interrupted = true;
            throw Chat2DataException(ErrorCode::AI_DEPENDENCY_FAILED);
        };
        // 业务在关键步骤检查关闭状态和整轮时限，写帧时也沿用这道检查。
        const auto check_open = [&]
        {
            if (state->closed || std::chrono::steady_clock::now() >= deadline)
                interrupt();
        };
        // 接受modelBridge中的业务帧，按顺序写入流，遇到缓冲区满时等待空间。
        const auto output = [&](const SendMessageFrame &frame)
        {
            check_open();
            butil::IOBuf data;
            data.append(frame.SerializeAsString());
            for (;;)
            {
                const auto status = brpc::StreamWrite(stream, data); // 发送一条序列化之后的protobuf
                if (status == 0)                                     // 发送成功
                    return;
                // EAGAIN 表示发送缓冲区暂时已满，发送缓冲区暂时满了时等待可写
                if (status != EAGAIN || brpc::StreamWait(stream, &due_time) != 0)
                    interrupt();
                check_open();
            }
        };

        auto code = ErrorCode::SUCCESS;
        std::string detail;
        try
        {
            _business.Send(input, *turn, output, check_open);
        }
        catch (const Chat2DataException &failure)
        {
            code = failure.Code();
            detail = failure.Description();
        }
        catch (const std::exception &)
        {
            code = ErrorCode::AI_PERSISTENCE_FAILED;
        }

        // 如果是断流或超时，Stream 可能已经无法写入，所以只记警告，不再尝试发错误帧
        if (interrupted)
            WRN("AI RPC {} 中断，请求 ID {}，会话 ID {}，错误码 {}", method, input.request_id(), input.chat_session_id(), static_cast<int>(code));
        else
        {
            // 如果 Stream 仍可用但业务失败，就发送一个 error 帧，让客户端知道错误原因。业务已经发出的部分内容可能已经到达客户端。
            LogRpc(method, input.request_id(), input.chat_session_id(), file_id, code);
            if (code != ErrorCode::SUCCESS)
            {
                SendMessageFrame frame;
                frame.mutable_error()->set_error_code(static_cast<int>(code));
                frame.mutable_error()->set_error_msg(detail.empty() ? error2String(code) : detail);
                // 握手后的业务错误走错误帧，发送时遇到关流就进入统一收尾。
                try
                {
                    output(frame);
                }
                catch (const Chat2DataException &)
                {
                }
            }
        }

        // 业务收尾后释放本轮会话操作权，再通知退出流程检查剩余工作。
        brpc::StreamClose(stream); // 内部会调用on_closed，通知业务线程退出
        turn.reset();
        std::lock_guard lock(_mutex);
        --_workers;
        _drained.notify_all();
    }

    int AIServiceImpl::on_received_messages(brpc::StreamId, butil::IOBuf *const[], std::size_t) { return 0; }
    void AIServiceImpl::on_idle_timeout(brpc::StreamId id) { brpc::StreamClose(id); }

    void AIServiceImpl::on_closed(brpc::StreamId id)
    {
        std::lock_guard lock(_mutex);
        const auto item = _streams.find(id);
        if (item != _streams.end())
        {
            // 先标记共享状态，再移除登记，发送方下次检查时即可退出
            item->second->closed = true;
            _streams.erase(item);
        }
        _drained.notify_all();
    }

    void AIServiceImpl::Drain()
    {
        std::vector<brpc::StreamId> streams;
        {
            std::lock_guard lock(_mutex);
            _closing = true;
            for (const auto &entry : _streams)
                streams.push_back(entry.first);
        }
        // 在锁外关闭流，让 on_closed 可以重新获取锁并移除登记。
        for (const auto stream : streams)
            brpc::StreamClose(stream);

        std::unique_lock lock(_mutex);
        _drained.wait(lock, [&]
                      { return _workers == 0 && _streams.empty(); });
    }
}

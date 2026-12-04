#pragma once
#include "Singleton.h"
#include <json/json.h>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>

// 一次通话的会话状态
struct CallSession {
	std::string call_id;
	int from_uid = 0;
	int to_uid = 0;
	int mode = 1;              // 1 语音 2 视频
	int state = 0;             // 0 振铃 1 通话中 2 已结束
	int64_t create_ts = 0;
	int64_t answer_ts = 0;
	int64_t deadline_ts = 0;   // 振铃超时时间点
	int64_t thread_id = 0;
};

// 通话信令管理器
//
// 说明：
// 1. HandleSignal 与 OnUserOffline 只在 LogicSystem 业务线程里调用；
// 2. 超时线程只做扫描，真正的状态变更仍然在 _mtx 保护下完成；
// 3. 媒体流不经过本服务，这里只做状态仲裁与信令转发。
class CallMgr : public Singleton<CallMgr>
{
	friend class Singleton<CallMgr>;
public:
	~CallMgr();

	// 处理客户端上行信令，返回给发起方的响应
	Json::Value HandleSignal(int from_uid, const Json::Value& msg);

	// 客户端断线：结束其进行中的通话并通知对端
	void OnUserOffline(int uid);

	// 启动跨服信令转发线程：本服用户在其他 ChatServer 上时，信令经 Redis 队列中转
	void StartCrossRelay();

private:
	CallMgr();

	void StartTimerThread();
	void TimeoutLoop();
	void CrossRelayLoop();

	Json::Value HandleInvite(int from_uid, const Json::Value& msg);
	Json::Value HandleAccept(int from_uid, const Json::Value& msg, CallSession& call);
	Json::Value HandleRelay(int from_uid, const Json::Value& msg, CallSession& call);

	// 结束通话（调用方必须已持有 _mtx）
	void EndCallLocked(CallSession& call, int reason);

	// 向指定用户推送通话信令：本服直接查 session，跨服写入对方服务器的 Redis 队列
	bool NotifyUser(int uid, const Json::Value& msg);
	bool NotifyUserWith(int uid, const Json::Value& msg, int req_id);
	void PublishCallRecordLocked(CallSession& call, int reason, int duration);

	std::shared_ptr<CallSession> FindByUserLocked(int uid);
	void EraseCallLocked(const std::string& call_id);

	std::mutex _mtx;
	std::unordered_map<std::string, std::shared_ptr<CallSession>> _calls;
	std::unordered_map<int, std::string> _user_calls;   // uid -> call_id
	std::thread _cross_thread;
	std::atomic<bool> _cross_stop;
	bool _cross_started;
	std::thread _timer_thread;
	std::atomic<bool> _stop;
	bool _timer_started;
};

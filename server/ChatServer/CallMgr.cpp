#include "CallMgr.h"
#include "const.h"
#include "ConfigMgr.h"
#include "MysqlMgr.h"
#include "RedisMgr.h"
#include "UserMgr.h"
#include "CSession.h"

#include <boost/uuid/uuid.hpp>
#include <boost/uuid/uuid_generators.hpp>
#include <boost/uuid/uuid_io.hpp>

#include <chrono>
#include <iostream>
#include <thread>
#include <vector>

namespace {

int64_t NowSeconds()
{
	return std::chrono::duration_cast<std::chrono::seconds>(
		std::chrono::system_clock::now().time_since_epoch()).count();
}

// 呼叫 ID：短 uuid，便于日志检索
std::string GenCallId()
{
	boost::uuids::random_generator gen;
	std::string id = boost::uuids::to_string(gen());
	return "c_" + id.substr(0, 12);
}

// 振铃超时（秒）：配置缺失或非法时回退到 35 秒
int CallTimeoutSeconds()
{
	std::string v = ConfigMgr::Inst()["Call"]["timeout"];
	if (v.empty()) {
		return 35;
	}
	try {
		int t = std::stoi(v);
		if (t <= 0 || t > 300) {
			return 35;
		}
		return t;
	}
	catch (...) {
		return 35;
	}
}

}  // namespace

CallMgr::CallMgr() : _stop(false), _timer_started(false)
{
	StartTimerThread();
}

CallMgr::~CallMgr()
{
	_stop = true;
	if (_timer_thread.joinable()) {
		_timer_thread.join();
	}
}

void CallMgr::StartTimerThread()
{
	if (_timer_started) {
		return;
	}
	_timer_started = true;
	_timer_thread = std::thread([this]() { TimeoutLoop(); });
}

// 只负责找出振铃超时的通话，状态变更仍在 _mtx 内完成
void CallMgr::TimeoutLoop()
{
	while (!_stop) {
		std::this_thread::sleep_for(std::chrono::seconds(1));
		if (_stop) {
			break;
		}

		std::lock_guard<std::mutex> lock(_mtx);
		int64_t now = NowSeconds();
		std::vector<std::shared_ptr<CallSession>> expired;
		for (const auto& kv : _calls) {
			const auto& call = kv.second;
			if (call->state == CALL_RINGING && call->deadline_ts > 0 && now >= call->deadline_ts) {
				expired.push_back(call);
			}
		}

		for (const auto& call : expired) {
			std::cout << "call ringing timeout, call_id:" << call->call_id << std::endl;
			EndCallLocked(*call, CALL_END_TIMEOUT);
		}
	}
}

Json::Value CallMgr::HandleSignal(int from_uid, const Json::Value& msg)
{
	Json::Value rsp;
	std::string action = msg["action"].asString();
	rsp["action"] = action;
	rsp["error"] = CALL_OK;

	if (from_uid <= 0 || action.empty()) {
		rsp["error"] = CALL_ERR_INVALID_PEER;
		return rsp;
	}

	// 只有 invite 会新建会话，先处理
	if (action == "invite") {
		return HandleInvite(from_uid, msg);
	}

	std::lock_guard<std::mutex> lock(_mtx);
	auto call_ptr = FindByUserLocked(from_uid);
	if (!call_ptr) {
		rsp["error"] = CALL_ERR_NOT_FOUND;
		return rsp;
	}
	CallSession& call = *call_ptr;

	// call_id 必须与会话一致，避免上一通电话的迟到消息影响新会话
	std::string call_id = msg["call_id"].asString();
	if (!call_id.empty() && call_id != call.call_id) {
		rsp["error"] = CALL_ERR_ILLEGAL_STATE;
		return rsp;
	}
	rsp["call_id"] = call.call_id;

	if (action == "accept") {
		if (call.state != CALL_RINGING || from_uid != call.to_uid) {
			rsp["error"] = CALL_ERR_ILLEGAL_STATE;
			return rsp;
		}
		return HandleAccept(from_uid, msg, call);
	}

	if (action == "reject") {
		EndCallLocked(call, CALL_END_REJECT);
		return rsp;
	}

	if (action == "cancel") {
		EndCallLocked(call, CALL_END_CANCEL);
		return rsp;
	}

	if (action == "hangup") {
		int reason = (from_uid == call.from_uid) ? CALL_END_HANGUP_CALLER : CALL_END_HANGUP_CALLEE;
		EndCallLocked(call, reason);
		return rsp;
	}

	if (action == "sdp" || action == "ice") {
		return HandleRelay(from_uid, msg, call);
	}

	rsp["error"] = CALL_ERR_ILLEGAL_STATE;
	return rsp;
}

Json::Value CallMgr::HandleInvite(int from_uid, const Json::Value& msg)
{
	Json::Value rsp;
	rsp["action"] = "invite";
	rsp["error"] = CALL_OK;

	int peer_uid = msg["peer_uid"].asInt();
	int mode = msg["mode"].asInt();
	int64_t thread_id = static_cast<int64_t>(msg["thread_id"].asInt());

	if (peer_uid <= 0 || peer_uid == from_uid || (mode != 1 && mode != 2)) {
		rsp["error"] = CALL_ERR_INVALID_PEER;
		return rsp;
	}

	// 被叫在线判定：登录时写入的 uip_{uid} 还在，说明长连接在
	std::string peer_ip;
	if (!RedisMgr::GetInstance()->Get(USERIPPREFIX + std::to_string(peer_uid), peer_ip)) {
		rsp["error"] = CALL_ERR_PEER_OFFLINE;
		return rsp;
	}

	std::string call_id = GenCallId();
	int timeout = CallTimeoutSeconds();
	int ttl = timeout + 60;

	// 用户级占位：SET NX 是原子的，双方同时呼叫时只有一个能成功
	auto redis = RedisMgr::GetInstance();
	std::string self_key = CALL_USER_PREFIX + std::to_string(from_uid);
	std::string peer_key = CALL_USER_PREFIX + std::to_string(peer_uid);

	if (!redis->SetNxWithTtl(self_key, call_id, ttl)) {
		rsp["error"] = CALL_ERR_ILLEGAL_STATE;
		return rsp;
	}

	if (!redis->SetNxWithTtl(peer_key, call_id, ttl)) {
		redis->Del(self_key);
		rsp["error"] = CALL_ERR_PEER_BUSY;
		return rsp;
	}

	auto call = std::make_shared<CallSession>();
	call->call_id = call_id;
	call->from_uid = from_uid;
	call->to_uid = peer_uid;
	call->mode = mode;
	call->state = CALL_RINGING;
	call->create_ts = NowSeconds();
	call->deadline_ts = call->create_ts + timeout;
	call->thread_id = thread_id;

	{
		std::lock_guard<std::mutex> lock(_mtx);
		_calls[call_id] = call;
		_user_calls[from_uid] = call_id;
		_user_calls[peer_uid] = call_id;
	}

	MysqlMgr::GetInstance()->CreateCallRecord(call_id, from_uid, peer_uid, mode, thread_id);

	Json::Value notify;
	notify["action"] = "invite";
	notify["call_id"] = call_id;
	notify["from_uid"] = from_uid;
	notify["peer_uid"] = peer_uid;
	notify["mode"] = mode;
	notify["thread_id"] = static_cast<int>(thread_id);
	notify["ts"] = static_cast<int>(call->create_ts);

	auto info = MysqlMgr::GetInstance()->GetUser(from_uid);
	if (info) {
		notify["from_name"] = info->nick.empty() ? info->name : info->nick;
		notify["from_icon"] = info->icon;
	}

	if (!NotifyUser(peer_uid, notify)) {
		std::lock_guard<std::mutex> lock(_mtx);
		EndCallLocked(*call, CALL_END_INTERNAL);
		rsp["error"] = CALL_ERR_PEER_OFFLINE;
		return rsp;
	}

	rsp["call_id"] = call_id;
	// 内网阶段不配置 STUN/TURN，客户端拿到空数组即只使用 host candidate
	rsp["ice_servers"] = Json::Value(Json::arrayValue);
	rsp["rtc_config"] = Json::Value(Json::objectValue);
	rsp["rtc_config"]["sdp_semantics"] = "unified_plan";
	return rsp;
}

Json::Value CallMgr::HandleAccept(int from_uid, const Json::Value& msg, CallSession& call)
{
	Json::Value rsp;
	rsp["action"] = "accept";
	rsp["error"] = CALL_OK;
	rsp["call_id"] = call.call_id;

	call.state = CALL_CONNECTED;
	call.answer_ts = NowSeconds();
	MysqlMgr::GetInstance()->SetCallAnswered(call.call_id);

	Json::Value notify = msg;
	notify["action"] = "accept";
	notify["call_id"] = call.call_id;
	notify["from_uid"] = call.from_uid;
	notify["peer_uid"] = call.to_uid;
	notify["ts"] = static_cast<int>(call.answer_ts);

	// 只通知主叫，被叫自己已经收到 RSP
	NotifyUser(call.from_uid, notify);
	return rsp;
}

Json::Value CallMgr::HandleRelay(int from_uid, const Json::Value& msg, CallSession& call)
{
	Json::Value rsp;
	rsp["action"] = msg["action"].asString();
	rsp["error"] = CALL_OK;
	rsp["call_id"] = call.call_id;

	if (call.state == CALL_ENDED) {
		rsp["error"] = CALL_ERR_NOT_FOUND;
		return rsp;
	}

	// SDP 超过 7KB 基本不可能协商成功，直接拒绝，避免分片
	if (msg["action"].asString() == "sdp" && msg["sdp"].asString().size() > 7000) {
		rsp["error"] = CALL_ERR_SDP_TOO_LARGE;
		return rsp;
	}

	int peer_uid = (from_uid == call.from_uid) ? call.to_uid : call.from_uid;
	Json::Value notify = msg;
	notify["call_id"] = call.call_id;
	notify["from_uid"] = from_uid;
	notify["peer_uid"] = peer_uid;
	notify["ts"] = static_cast<int>(NowSeconds());

	if (!NotifyUser(peer_uid, notify)) {
		rsp["error"] = CALL_ERR_PEER_OFFLINE;
	}
	return rsp;
}

void CallMgr::EndCallLocked(CallSession& call, int reason)
{
	if (call.state == CALL_ENDED) {
		return;
	}

	int64_t now = NowSeconds();
	int duration = 0;
	if (call.answer_ts > 0 && now > call.answer_ts) {
		duration = static_cast<int>(now - call.answer_ts);
	}
	call.state = CALL_ENDED;

	RedisMgr::GetInstance()->Del(CALL_USER_PREFIX + std::to_string(call.from_uid));
	RedisMgr::GetInstance()->Del(CALL_USER_PREFIX + std::to_string(call.to_uid));
	MysqlMgr::GetInstance()->CloseCallRecord(call.call_id, reason, duration);

	Json::Value notify;
	notify["action"] = "hangup";
	notify["call_id"] = call.call_id;
	notify["reason"] = reason;
	notify["duration"] = duration;
	notify["from_uid"] = call.from_uid;
	notify["peer_uid"] = call.to_uid;
	notify["ts"] = static_cast<int>(now);
	NotifyUser(call.from_uid, notify);
	NotifyUser(call.to_uid, notify);

	std::cout << "call ended, call_id:" << call.call_id
		<< " reason:" << reason << " duration:" << duration << std::endl;

	EraseCallLocked(call.call_id);
}

void CallMgr::OnUserOffline(int uid)
{
	std::lock_guard<std::mutex> lock(_mtx);
	auto call_ptr = FindByUserLocked(uid);
	if (!call_ptr) {
		return;
	}
	EndCallLocked(*call_ptr, CALL_END_DISCONNECT);
}

bool CallMgr::NotifyUser(int uid, const Json::Value& msg)
{
	std::string server_name;
	if (!RedisMgr::GetInstance()->Get(USERIPPREFIX + std::to_string(uid), server_name)) {
		return false;
	}

	auto& cfg = ConfigMgr::Inst();
	std::string self_name = cfg["SelfServer"]["Name"];
	if (server_name == self_name) {
		auto session = UserMgr::GetInstance()->GetSession(uid);
		if (!session) {
			return false;
		}
		session->Send(msg.toStyledString(), ID_NOTIFY_CALL_SIGNAL_REQ);
		return true;
	}

	// 跨服推送需要新增 ChatService::NotifyCallSignal，P0 阶段先不支持，
	// 让主叫收到"对方不在线"，避免出现只响铃一半的状态。
	std::cout << "call signal cross server not supported yet, uid:" << uid
		<< " server:" << server_name << std::endl;
	return false;
}

std::shared_ptr<CallSession> CallMgr::FindByUserLocked(int uid)
{
	auto it = _user_calls.find(uid);
	if (it == _user_calls.end()) {
		return nullptr;
	}

	auto call_it = _calls.find(it->second);
	if (call_it == _calls.end()) {
		_user_calls.erase(it);
		return nullptr;
	}
	return call_it->second;
}

void CallMgr::EraseCallLocked(const std::string& call_id)
{
	auto it = _calls.find(call_id);
	if (it == _calls.end()) {
		return;
	}

	int from_uid = it->second->from_uid;
	int to_uid = it->second->to_uid;

	auto from_it = _user_calls.find(from_uid);
	if (from_it != _user_calls.end() && from_it->second == call_id) {
		_user_calls.erase(from_it);
	}

	auto to_it = _user_calls.find(to_uid);
	if (to_it != _user_calls.end() && to_it->second == call_id) {
		_user_calls.erase(to_it);
	}

	_calls.erase(it);
}

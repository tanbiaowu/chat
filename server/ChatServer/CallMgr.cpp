#include "CallMgr.h"
#include "const.h"
#include "data.h"
#include "utils.h"
#include "ConfigMgr.h"
#include "MysqlMgr.h"
#include "RedisMgr.h"
#include "UserMgr.h"
#include "CSession.h"

#include <boost/uuid/uuid.hpp>
#include <boost/uuid/uuid_generators.hpp>
#include <boost/uuid/uuid_io.hpp>

#include <chrono>
#include <cstdio>
#include <iostream>
#include <sstream>
#include <thread>
#include <vector>

namespace {

const char* CROSS_CALL_QUEUE_PREFIX = "call:cross:";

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

// ICE 配置：config.ini [Call] ice_servers 用逗号分隔，单个条目支持
//   stun:host:port
//   turn:host:port|user|password
// 内网阶段留空即只用 host candidate，客户端拿到的就是空数组
Json::Value BuildIceServers(const std::string& raw)
{
	Json::Value arr(Json::arrayValue);
	if (raw.empty()) {
		return arr;
	}

	std::stringstream ss(raw);
	std::string item;
	while (std::getline(ss, item, ',')) {
		// 去空白
		auto begin = item.find_first_not_of(" \t\r\n");
		if (begin == std::string::npos) {
			continue;
		}
		auto end = item.find_last_not_of(" \t\r\n");
		item = item.substr(begin, end - begin + 1);
		if (item.empty()) {
			continue;
		}

		std::string url = item;
		std::string user;
		std::string pass;
		auto p1 = item.find('|');
		if (p1 != std::string::npos) {
			url = item.substr(0, p1);
			auto p2 = item.find('|', p1 + 1);
			if (p2 == std::string::npos) {
				user = item.substr(p1 + 1);
			}
			else {
				user = item.substr(p1 + 1, p2 - p1 - 1);
				pass = item.substr(p2 + 1);
			}
		}

		Json::Value server(Json::objectValue);
		Json::Value urls(Json::arrayValue);
		urls.append(url);
		server["urls"] = urls;
		if (!user.empty()) {
			server["username"] = user;
		}
		if (!pass.empty()) {
			server["credential"] = pass;
		}
		arr.append(server);
	}
	return arr;
}

}  // namespace


CallMgr::CallMgr() : _stop(false), _timer_started(false), _cross_stop(false), _cross_started(false)
{
	StartTimerThread();
}

CallMgr::~CallMgr()
{
	_stop = true;
	_cross_stop = true;
	if (_timer_thread.joinable()) {
		_timer_thread.join();
	}
	if (_cross_thread.joinable()) {
		_cross_thread.join();
	}
}

void CallMgr::StartCrossRelay()
{
	if (_cross_started) {
		return;
	}
	_cross_started = true;
	_cross_thread = std::thread([this]() { CrossRelayLoop(); });
}

// 跨服信令转发：BLPOP 阻塞等本服队列，取到后按 uid 找到本服会话下发
void CallMgr::CrossRelayLoop()
{
	const std::string key = std::string(CROSS_CALL_QUEUE_PREFIX) +
		ConfigMgr::Inst()["SelfServer"]["Name"];
	Json::Reader reader;

	while (!_cross_stop) {
		std::string payload;
		if (!RedisMgr::GetInstance()->BLPop(key, payload, 1)) {
			continue;
		}

		Json::Value relay;
		if (!reader.parse(payload, relay)) {
			std::cout << "cross call relay: bad payload" << std::endl;
			continue;
		}

		const int uid = relay["uid"].asInt();
		Json::Value msg = relay["msg"];
		auto session = UserMgr::GetInstance()->GetSession(uid);
		if (!session) {
			std::cout << "cross call relay: session gone, uid:" << uid << std::endl;
			continue;
		}
		const int req_id = relay.isMember("id") ? relay["id"].asInt() : ID_NOTIFY_CALL_SIGNAL_REQ;
		session->Send(msg.toStyledString(), req_id);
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
	// ICE 由服务器下发（config.ini [Call] ice_servers），内网留空即只用 host candidate
	rsp["ice_servers"] = BuildIceServers(ConfigMgr::Inst()["Call"]["ice_servers"]);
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
	PublishCallRecordLocked(call, reason, duration);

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
	return NotifyUserWith(uid, msg, ID_NOTIFY_CALL_SIGNAL_REQ);
}

// Same routing as NotifyUser, but the req id is decided by the caller:
// call signalling -> ID_NOTIFY_CALL_SIGNAL_REQ,
// call record card -> ID_NOTIFY_TEXT_CHAT_MSG_REQ (rendered in the chat list).
bool CallMgr::NotifyUserWith(int uid, const Json::Value& msg, int req_id)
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
		session->Send(msg.toStyledString(), req_id);
		return true;
	}

	// 跨服：信令写入对方服务器的 Redis 队列 call:cross:<server_name>，
	// 由对方的跨服转发线程取出后投给本机会话（不依赖 gRPC 服务定义变更）
	Json::Value relay;
	relay["uid"] = uid;
	relay["msg"] = msg;
	relay["id"] = req_id;
	if (RedisMgr::GetInstance()->RPush(CROSS_CALL_QUEUE_PREFIX + server_name,
		relay.toStyledString())) {
		return true;
	}
	std::cout << "call signal relay failed, uid:" << uid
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


// Publish a chat message into the conversation so the client can draw a call card.
// One row, sender = caller, receiver = callee; both sides are notified.
// content is compact JSON:
// {"call":1,"mode":2,"duration":151,"reason":1,"answered":1,"from_uid":..,"to_uid":..}
void CallMgr::PublishCallRecordLocked(CallSession& call, int reason, int duration)
{
	if (call.thread_id <= 0) {
		return;	// not started from a chat window, nothing to insert
	}

	const bool answered = (call.answer_ts > 0);

	// Compact JSON built by hand: the bundled jsoncpp has no StreamWriterBuilder.
	char cbuf[256];
	std::snprintf(cbuf, sizeof(cbuf),
		"{\"call\":1,\"mode\":%d,\"duration\":%d,\"reason\":%d,\"answered\":%d,"
		"\"from_uid\":%d,\"to_uid\":%d}",
		call.mode, duration, reason, answered ? 1 : 0, call.from_uid, call.to_uid);
	const std::string content_str = cbuf;

	auto chat_msg = std::make_shared<ChatMessage>();
	chat_msg->message_id = 0;
	chat_msg->thread_id = static_cast<int>(call.thread_id);
	chat_msg->sender_id = call.from_uid;
	chat_msg->recv_id = call.to_uid;
	chat_msg->unique_id = call.call_id;
	chat_msg->content = content_str;
	chat_msg->chat_time = getCurrentTimestamp();
	chat_msg->status = 2;
	chat_msg->msg_type = static_cast<int>(ChatMsgType::CALL);

	if (!MysqlMgr::GetInstance()->AddChatMsg(chat_msg)) {
		std::cout << "publish call record failed, call_id:" << call.call_id << std::endl;
		return;
	}

	Json::Value notify;
	notify["error"] = ErrorCodes::Success;
	notify["fromuid"] = call.from_uid;
	notify["touid"] = call.to_uid;
	notify["thread_id"] = static_cast<int>(call.thread_id);

	Json::Value item;
	item["message_id"] = chat_msg->message_id;
	item["unique_id"] = chat_msg->unique_id;
	item["content"] = chat_msg->content;
	item["status"] = chat_msg->status;
	item["chat_time"] = chat_msg->chat_time;
	item["msg_type"] = chat_msg->msg_type;
	notify["chat_datas"].append(item);

	NotifyUserWith(call.from_uid, notify, ID_NOTIFY_TEXT_CHAT_MSG_REQ);
	NotifyUserWith(call.to_uid, notify, ID_NOTIFY_TEXT_CHAT_MSG_REQ);

	std::cout << "call record published, call_id:" << call.call_id
		<< " msg_id:" << chat_msg->message_id
		<< " answered:" << (answered ? 1 : 0) << std::endl;
}

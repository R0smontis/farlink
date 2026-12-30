package api_test

import (
	"encoding/json"
	"strings"
	"testing"
)

// This is a real authenticated HTTP/WS round trip. The simulated router just
// checks the command it received. There is no network packet sender in this test.
func TestScopedWakeAcrossAccounts(t *testing.T) {
	e := newTestEnv(t)
	owner, guest, other := e.routerAccount("primary"), e.routerAccount("guest"), e.routerAccount("other")
	const mac = "02:ab:cd:ef:12:34"
	const ownerMAC = "02:ab:cd:ef:12:35"
	const request = "beefbeefbeefbeefbeefbeefbeefbeef"
	const devices = "/api/v1/devices"
	const wake = routersPath + "/wake"
	call := func(want int, verb, url, token string, body any) map[string]any {
		t.Helper()
		status, res := e.httpJSON(verb, url, token, body)
		if status != want {
			t.Fatalf("%s %s: got %d want %d: %v", verb, url, status, want, res)
		}
		return res
	}
	presence := func(token string, online bool) string {
		t.Helper()
		res := call(200, "GET", devices, token, nil)
		if res["router_online"] != online {
			t.Fatalf("wrong route status: %v", res["router_online"])
		}
		return res["devices"].([]any)[0].(map[string]any)["device_id"].(string)
	}
	guestID := presence(guest, false)
	otherID := presence(other, false)
	for token, id := range map[string]string{guest: guestID, other: otherID} {
		call(200, "PUT", devices+"/"+id, token, map[string]string{"wake_mac": mac})
	}
	home := call(201, "POST", routersPath, owner, map[string]string{"identity": "house", "name": "Private home"})
	routerPath := routersPath + "/" + home["router_id"].(string)
	ws := e.connectRouter(home)
	report := func(id string, active bool) {
		t.Helper()
		items := []map[string]string{}
		if id != "" {
			items = append(items, map[string]string{"mac": mac, "account": "guest", "request_id": id})
		}
		sendJSON(t, ws, map[string]any{"type": "lan_hosts", "hosts": []map[string]string{
			{"mac": ownerMAC, "ip": "192.0.2.42", "hostname": "Secret computer"},
		}, "wake_assignments": items})
		ack := readJSON(t, ws)
		if ack["type"] != "lan_hosts_ack" || ack["status"] != "ok" {
			t.Fatalf("ack %v", ack)
		}
		ids, ok := ack["active_wake_assignments"].([]any)
		if !ok || (active && (len(ids) != 1 || ids[0] != id)) || (!active && len(ids) != 0) {
			t.Fatalf("wrong assignment status %v", ack)
		}
	}
	report(request, false)
	presence(guest, false)
	presence(owner, true)
	target := map[string]string{"device_id": guestID, "mac": mac}
	call(503, "POST", wake, guest, target)
	call(503, "POST", wake, owner, target)
	approval := map[string]any{"mac": mac, "request_id": request, "allow": true}
	approvalPath := devices + "/" + guestID + "/router-wake"
	call(401, "PUT", approvalPath, "", approval)
	call(404, "PUT", devices+"/"+otherID+"/router-wake", other, approval)
	call(404, "PUT", approvalPath, owner, approval)
	call(404, "PUT", approvalPath, guest, map[string]any{"mac": ownerMAC, "request_id": request, "allow": true})
	call(200, "PUT", approvalPath, guest, approval)
	report(request, true)
	presence(guest, true)
	presence(other, false)
	list := call(200, "GET", routersPath, guest, nil)
	if len(list["routers"].([]any)) != 0 || list["router_online"] != true {
		t.Fatalf("wrong managed router list %v", list)
	}
	listed, _ := json.Marshal(call(200, "GET", routersPath, owner, nil))
	if strings.Contains(string(listed), mac) || strings.Contains(string(listed), "guest") {
		t.Fatal("leaked assigned host")
	}
	call(404, "DELETE", routerPath, guest, nil)
	call(404, "POST", routerPath+"/wake", guest, target)
	call(503, "POST", wake, guest, map[string]string{"mac": ownerMAC})
	call(503, "POST", wake, guest, map[string]string{"mac": mac, "device_id": otherID})
	call(503, "POST", wake, other, map[string]string{"mac": mac})
	call(503, "POST", wake, owner, map[string]string{"mac": mac})
	check := func(token string, body map[string]string, expectedMAC, scope string) {
		t.Helper()
		done := e.startWake(token, wake, body)
		cmd := readJSON(t, ws)
		if cmd["type"] != "wol_request" || cmd["mac"] != expectedMAC || cmd["account"] != nil || cmd["device_id"] != nil {
			t.Fatalf("wrong command %v", cmd)
		}
		if id, _ := cmd["assignment_id"].(string); id != scope {
			t.Fatalf("scope mismatch %q", id)
		}
		sendJSON(t, ws, map[string]any{"type": "wol_result", "request_id": cmd["request_id"], "status": "sent", "packets_sent": 1})
		response := done(200)
		if scope != "" && (response["router_id"] != "" || response["router_name"] != "") {
			t.Fatalf("router metadata leaked: %v", response)
		}
	}
	check(owner, map[string]string{"mac": ownerMAC}, ownerMAC, "")
	check(guest, target, mac, request)
	check(guest, map[string]string{"device_id": guestID}, mac, request)
	check(guest, map[string]string{"mac": mac}, mac, request)
	ws = e.connectRouter(home)
	call(503, "POST", wake, guest, target) // Previous socket cannot authorize the new one.
	report(request, true)
	check(guest, target, mac, request)
	approval["allow"] = false
	call(200, "PUT", approvalPath, guest, approval)
	presence(guest, false)
	call(503, "POST", wake, guest, target)
	report(request, false)
	approval["allow"] = true
	call(200, "PUT", approvalPath, guest, approval)
	report(strings.Repeat("e", 32), false)
	presence(guest, false)
	call(404, "PUT", approvalPath, guest, approval)
	report("", false)
	call(503, "POST", wake, guest, target)
}

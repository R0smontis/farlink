package api_test

import (
	"net/http"
	"testing"
	"time"

	"github.com/gorilla/websocket"
)

func TestAccountDeviceNameWakeMACAndUpdateEvents(t *testing.T) {
	e := newTestEnv(t)
	const username, password = "owner", "device-name-test"
	if _, err := e.store.CreateUser(username, password, false, time.Now()); err != nil {
		t.Fatal(err)
	}
	observer := e.dialWS()
	observerKey, observerPrivate := genEd25519(t)
	observerID, _, _ := deviceKeyLogin(t, observer, "", observerKey, observerPrivate)
	login := func(device map[string]any, want int) map[string]any {
		t.Helper()
		code, response := e.httpJSON("POST", "/api/v1/auth/login", "", map[string]any{
			"username": username, "password": password, "device": device,
		})
		if code != want {
			t.Fatalf("login status %d, want %d, error %v", code, want, response["error"])
		}
		return response
	}
	access := login(makeBind(username, observerID, observerKey, observerPrivate, "Phone", "android"), 200)["access_token"].(string)
	host := e.dialWS()
	key, priv := genEd25519(t)
	id, _, _ := deviceKeyLogin(t, host, "", key, priv)
	bind := makeBind(username, id, key, priv, " LocalHost ", "windows")
	bind["wake_mac"] = "ff:ff:ff:ff:ff:ff"
	if response := login(bind, 400); response["error"] != "invalid_mac" {
		t.Fatalf("invalid login MAC: %v", response["error"])
	}
	bind["wake_mac"] = "A0-AD-9F-17-64-85"
	const firstMAC = "a0:ad:9f:17:64:85"
	initial := login(bind, 200)["device"].(map[string]any)
	if initial["host_name"] != "" || initial["wake_mac"] != firstMAC {
		t.Fatalf("bad initial device: %v", initial)
	}
	if event := readJSON(t, observer); event["type"] != "account_device_joined" {
		t.Fatalf("missing join event: %v", event)
	}
	checkEvent := func(name, alias, mac string) {
		t.Helper()
		for _, socket := range []*websocket.Conn{observer, host} {
			event := readJSON(t, socket)
			d, ok := event["device"].(map[string]any)
			if event["type"] != "account_device_updated" || !ok || d["device_id"] != id ||
				d["host_name"] != name || d["alias"] != alias || d["wake_mac"] != mac || d["auto_trust_enabled"] != true {
				t.Fatalf("unexpected update: %v", event)
			}
		}
	}
	bind["host_name"] = " Desktop "
	delete(bind, "wake_mac")
	login(bind, 200)
	checkEvent("Desktop", "", firstMAC)
	bind["host_name"] = "localhost.localdomain"
	bind["wake_mac"] = ""
	if device := login(bind, 200)["device"].(map[string]any); device["host_name"] != "Desktop" || device["wake_mac"] != firstMAC {
		t.Fatalf("relogin erased the real host or MAC: %v", device)
	}
	const secondMAC = "02:11:22:33:44:56"
	bind["wake_mac"] = secondMAC
	login(bind, 200)
	checkEvent("Desktop", "", secondMAC)
	path := "/api/v1/devices/" + id
	if status, response := e.httpJSON("PUT", path, access, map[string]string{"wake_mac": "01:23:45:67:89:ab"}); status != 400 || response["error"] != "invalid_mac" {
		t.Fatalf("invalid patch MAC: %d %v", status, response)
	}
	for _, tc := range []struct {
		patch            map[string]string
		name, alias, mac string
	}{
		{map[string]string{"host_name": " aNdRoId ", "alias": " Lab PC ", "wake_mac": ""}, "Desktop", "Lab PC", secondMAC},
		{map[string]string{"host_name": "unknown", "wake_mac": firstMAC}, "Desktop", "Lab PC", firstMAC},
		{map[string]string{"host_name": "Office-PC"}, "Office-PC", "Lab PC", firstMAC},
		{map[string]string{"alias": ""}, "Office-PC", "", firstMAC},
	} {
		if status, response := e.httpJSON("PUT", path, access, tc.patch); status != 200 {
			t.Fatalf("device patch: %d %v", status, response)
		}
		checkEvent(tc.name, tc.alias, tc.mac)
	}
}

func TestAccountDeviceQuickLaunchSync(t *testing.T) {
	e := newTestEnv(t)
	const username, password = "quick-owner", "quick-launch-test"
	if _, err := e.store.CreateUser(username, password, false, time.Now()); err != nil {
		t.Fatal(err)
	}
	observer := e.dialWS()
	observerKey, observerPrivate := genEd25519(t)
	observerID, _, _ := deviceKeyLogin(t, observer, "", observerKey, observerPrivate)
	login := func(device map[string]any) map[string]any {
		t.Helper()
		status, response := e.httpJSON("POST", "/api/v1/auth/login", "", map[string]any{
			"username": username, "password": password, "device": device,
		})
		if status != http.StatusOK {
			t.Fatalf("login status %d: %v", status, response)
		}
		return response
	}
	ownerAccess := login(makeBind(username, observerID, observerKey, observerPrivate, "Phone", "android"))["access_token"].(string)
	host := e.dialWS()
	hostKey, hostPrivate := genEd25519(t)
	hostID, _, _ := deviceKeyLogin(t, host, "", hostKey, hostPrivate)
	const initial = `{"version":1,"items":[{"id":"a","title":"微信","command":"/Applications/WeChat.app"}]}`
	bind := makeBind(username, hostID, hostKey, hostPrivate, "Host", "macos")
	bind["quick_launch_json"] = initial
	if device := login(bind)["device"].(map[string]any); device["quick_launch_json"] != initial {
		t.Fatalf("login did not store quick launch data: %v", device)
	}
	if event := readJSON(t, observer); event["type"] != "account_device_joined" ||
		event["device"].(map[string]any)["quick_launch_json"] != initial {
		t.Fatalf("join event missing quick launch data: %v", event)
	}
	readDevices := func() map[string]any {
		t.Helper()
		status, body := e.httpJSON("GET", "/api/v1/devices", ownerAccess, nil)
		if status != http.StatusOK {
			t.Fatalf("list devices: %d", status)
		}
		for _, item := range body["devices"].([]any) {
			device := item.(map[string]any)
			if device["device_id"] == hostID {
				return device
			}
		}
		t.Fatalf("device %s missing from list: %v", hostID, body)
		return nil
	}
	if device := readDevices(); device["quick_launch_json"] != initial {
		t.Fatalf("device list missing quick launch data: %v", device)
	}
	const updated = `{"version":1,"items":[{"id":"b","title":"系统设置","command":"/System/Applications/System Settings.app"}]}`
	status, response := e.httpJSON("PUT", "/api/v1/devices/"+hostID, ownerAccess,
		map[string]any{"quick_launch_json": updated})
	if status != http.StatusOK || response["device"].(map[string]any)["quick_launch_json"] != updated {
		t.Fatalf("update quick launch: %d %v", status, response)
	}
	if event := readJSON(t, observer); event["type"] != "account_device_updated" ||
		event["device"].(map[string]any)["quick_launch_json"] != updated {
		t.Fatalf("update event missing quick launch data: %v", event)
	}
	delete(bind, "quick_launch_json")
	if device := login(bind)["device"].(map[string]any); device["quick_launch_json"] != updated {
		t.Fatalf("relogin erased quick launch data: %v", device)
	}
	status, response = e.httpJSON("PUT", "/api/v1/devices/"+hostID, ownerAccess,
		map[string]any{"quick_launch_json": ""})
	if status != http.StatusOK || response["device"].(map[string]any)["quick_launch_json"] != nil {
		t.Fatalf("clear quick launch: %d %v", status, response)
	}
	if event := readJSON(t, observer); event["type"] != "account_device_updated" ||
		event["device"].(map[string]any)["quick_launch_json"] != nil {
		t.Fatalf("clear event still carries quick launch data: %v", event)
	}
	if device := readDevices(); device["quick_launch_json"] != nil {
		t.Fatalf("device list still carries cleared quick launch data: %v", device)
	}
}

func TestWakeByAccountDeviceID(t *testing.T) {
	e := newTestEnv(t)
	owner, other := e.routerAccount("owner"), e.routerAccount("other")
	devices := func(token string, online int) map[string]any {
		t.Helper()
		status, body := e.httpJSON("GET", "/api/v1/devices", token, nil)
		if status != 200 || body["router_online"] != (online > 0) || body["online_router_count"] != float64(online) {
			t.Fatalf("unexpected router status: %d %v", status, body)
		}
		return body["devices"].([]any)[0].(map[string]any)
	}
	initial := devices(owner, 0)
	if initial["wake_mac"] != "" {
		t.Fatalf("missing empty wake_mac: %v", initial)
	}
	id := initial["device_id"].(string)
	path := "/api/v1/devices/" + id
	patch := func(values map[string]string) {
		t.Helper()
		if status, body := e.httpJSON("PUT", path, owner, values); status != 200 {
			t.Fatalf("account device patch: %d %v", status, body)
		}
	}
	patch(map[string]string{"host_name": "ZZR-Desktop.local."})
	status, binding := e.httpJSON("POST", routersPath, owner, map[string]string{"identity": "home", "name": "Tenda-BE12Pro"})
	if status != http.StatusCreated {
		t.Fatalf("router registration: %d", status)
	}
	ws := e.connectRouter(binding)
	const inferred = "a0:ad:9f:17:64:85"
	const saved = "02:01:02:03:04:05"
	lanHost := map[string]string{"hostname": "zzr-Desktop", "mac": inferred, "ip": "192.168.1.64"}
	report := func(hosts []map[string]string) {
		t.Helper()
		sendJSON(t, ws, map[string]any{"type": "lan_hosts", "hosts": hosts})
		if ack := readJSON(t, ws); ack["type"] != "lan_hosts_ack" || ack["status"] != "ok" {
			t.Fatalf("LAN snapshot rejected: %v", ack)
		}
	}
	report([]map[string]string{lanHost, {"hostname": "Phone", "mac": saved, "ip": "192.168.1.65"}})
	if d := devices(owner, 1); d["wake_mac"] != inferred || d["wake_mac_inferred"] != true {
		t.Fatalf("hostname fallback: %v", d)
	}
	if d := devices(other, 0); d["wake_mac"] != "" {
		t.Fatalf("leaked a LAN host between accounts: %v", d)
	}
	target := map[string]string{"device_id": id}
	if status, _ := e.httpJSON("POST", routersPath+"/wake", other, target); status != 404 {
		t.Fatalf("cross-account device lookup status %d", status)
	}
	wake := func(expected string) {
		t.Helper()
		done := e.startWake(owner, routersPath+"/wake", target)
		request := readJSON(t, ws)
		if request["type"] != "wol_request" || request["mac"] != expected || request["device_id"] != nil {
			t.Fatalf("unexpected router command: %v", request)
		}
		sendJSON(t, ws, map[string]any{"type": "wol_result", "request_id": request["request_id"], "status": "sent", "packets_sent": 1})
		if response := done(200); response["router_name"] != "Tenda-BE12Pro" || response["mac"] != expected {
			t.Fatalf("incorrect wake confirmation: %v", response)
		}
	}
	wake(inferred)
	patch(map[string]string{"host_name": "different", "alias": " ZZR-desktop "})
	if d := devices(owner, 1); d["wake_mac"] != inferred {
		t.Fatalf("alias fallback: %v", d)
	}
	report([]map[string]string{lanHost, {"hostname": "ZZR-DESKTOP", "mac": saved, "ip": "192.168.1.65"}})
	if d := devices(owner, 1); d["wake_mac"] != "" {
		t.Fatalf("ambiguous name resolved to a MAC: %v", d)
	}
	if status, response := e.httpJSON("POST", routersPath+"/wake", owner, target); status != 404 || response["error"] != "wake_mac_unknown" {
		t.Fatalf("ambiguous wake: %d %v", status, response)
	}
	report([]map[string]string{lanHost})
	patch(map[string]string{"wake_mac": saved})
	if d := devices(owner, 1); d["wake_mac"] != saved || d["wake_mac_inferred"] == true {
		t.Fatalf("saved MAC lost priority: %v", d)
	}
	wake(saved)
	target["mac"] = inferred
	wake(inferred)
}

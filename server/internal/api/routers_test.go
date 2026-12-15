package api_test

import (
	"bytes"
	"encoding/json"
	"net/http"
	"strings"
	"testing"
	"time"

	"github.com/gorilla/websocket"
)

const routersPath = "/api/v1/routers"

func (e *testEnv) routerAccount(username string) string {
	e.t.Helper()
	const password = "router-test-only"
	if _, err := e.store.CreateUser(username, password, false, time.Now()); err != nil {
		e.t.Fatal(err)
	}
	pub, priv := genEd25519(e.t)
	id, _, _ := deviceKeyLogin(e.t, e.dialWS(), "", pub, priv)
	status, login := e.httpJSON("POST", "/api/v1/auth/login", "", map[string]any{
		"username": username, "password": password,
		"device": makeBind(username, id, pub, priv, "Phone", "android"),
	})
	if status != http.StatusOK {
		e.t.Fatalf("account login status %d", status)
	}
	return login["access_token"].(string)
}

func (e *testEnv) connectRouter(binding map[string]any) *websocket.Conn {
	e.t.Helper()
	url := "ws" + strings.TrimPrefix(e.server.URL, "http") + "/router/ws"
	if binding["ws_url"] != url {
		e.t.Fatalf("unexpected WebSocket URL %v", binding["ws_url"])
	}
	ws, _, err := websocket.DefaultDialer.Dial(url, http.Header{"Authorization": {"Bearer " + binding["token"].(string)}})
	if err != nil {
		e.t.Fatal(err)
	}
	e.t.Cleanup(func() { _ = ws.Close() })
	if msg := readJSON(e.t, ws); msg["type"] != "router_connected" || msg["router_id"] != binding["router_id"] {
		e.t.Fatalf("unexpected router welcome %v", msg)
	}
	return ws
}

func (e *testEnv) rejectRouterToken(token string) {
	e.t.Helper()
	url := "ws" + strings.TrimPrefix(e.server.URL, "http") + "/router/ws"
	ws, response, err := websocket.DefaultDialer.Dial(url, http.Header{"Authorization": {"Bearer " + token}})
	if ws != nil {
		_ = ws.Close()
	}
	if response != nil {
		_ = response.Body.Close()
	}
	if err == nil || response == nil || response.StatusCode != http.StatusUnauthorized {
		e.t.Fatal("unexpectedly accepted an invalid router credential")
	}
}

// Start a real HTTP request and leave the test goroutine free to act as the
// router. Read errors and assertions stay on the test goroutine.
func (e *testEnv) startWake(access, path string, target map[string]string) func(int) map[string]any {
	e.t.Helper()
	data, err := json.Marshal(target)
	if err != nil {
		e.t.Fatal(err)
	}
	req, err := http.NewRequest("POST", e.server.URL+path, bytes.NewReader(data))
	if err != nil {
		e.t.Fatal(err)
	}
	req.Header.Set("Authorization", "Bearer "+access)
	req.Header.Set("Content-Type", "application/json")
	type response struct {
		r *http.Response
		err error
	}
	done := make(chan response, 1)
	go func() {
		client := http.Client{Timeout: 4 * time.Second}
		r, err := client.Do(req)
		done <- response{r, err}
	}()
	return func(expected int) map[string]any {
		e.t.Helper()
		resp := <-done
		if resp.err != nil {
			e.t.Fatal(resp.err)
		}
		defer resp.r.Body.Close()
		var body map[string]any
		if err := json.NewDecoder(resp.r.Body).Decode(&body); err != nil || resp.r.StatusCode != expected {
			e.t.Fatalf("wake status %d body %v error %v", resp.r.StatusCode, body, err)
		}
		return body
	}
}

func TestRouterBindLANSyncAndRemoteWake(t *testing.T) {
	e := newTestEnv(t)
	access := e.routerAccount("owner")
	if status, _ := e.httpJSON("POST", routersPath+"/bind-code", "", nil); status != 401 {
		t.Fatalf("unauthenticated pairing code status %d", status)
	}
	status, code := e.httpJSON("POST", routersPath+"/bind-code", access, nil)
	if status != 201 || code["expires_at"].(float64) <= float64(time.Now().Unix()) {
		t.Fatalf("issue pairing code status %d", status)
	}
	pair := map[string]any{"code": code["code"], "identity": "openwrt-home", "name": "Home", "lan_mac": "02:00:00:00:00:01"}
	status, home := e.httpJSON("POST", routersPath+"/bind", "", pair)
	if status != 201 {
		t.Fatalf("redeem pairing code status %d", status)
	}
	if status, _ := e.httpJSON("POST", routersPath+"/bind", "", pair); status != 401 {
		t.Fatalf("replayed code status %d", status)
	}
	e.rejectRouterToken(access)
	if status, _ := e.httpJSON("GET", routersPath, home["token"].(string), nil); status != 401 {
		t.Fatalf("router credential used as account bearer, status %d", status)
	}
	id := home["router_id"].(string)
	devicePath := routersPath+"/"+id
	const target = "aa:bb:cc:dd:ee:ff"
	wake := map[string]string{"mac": target}
	if status, result := e.httpJSON("POST", devicePath+"/wake", access, wake); status != 503 || result["error"] != "router_offline" {
		t.Fatalf("offline status %d %v", status, result)
	}
	ws := e.connectRouter(home)
	sendJSON(t, ws, map[string]any{"type": "lan_hosts", "hosts": []map[string]string{{
		"mac": "AA:BB:CC:DD:EE:FF", "ip": "192.168.1.42", "hostname": "desktop",
	}}})
	if ack := readJSON(t, ws); ack["type"] != "lan_hosts_ack" || ack["status"] != "ok" {
		t.Fatalf("unexpected LAN report response %v", ack)
	}
	status, listed := e.httpJSON("GET", routersPath, access, nil)
	routers := listed["routers"].([]any)
	if status != 200 || len(routers) != 1 || listed["router_online"] != true || listed["online_router_count"] != float64(1) {
		t.Fatalf("list routers status %d, router count %d", status, len(routers))
	}
	router := routers[0].(map[string]any)
	host := router["lan_hosts"].([]any)[0].(map[string]any)
	if router["online"] != true || router["router_id"] != id || router["token"] != nil || host["mac"] != target || host["hostname"] != "desktop" || host["ip"] != "192.168.1.42" {
		t.Fatal("wrong public router record or LAN snapshot")
	}
	status, second := e.httpJSON("POST", routersPath, access, map[string]string{"identity": "second"})
	if status != 201 {
		t.Fatalf("direct bind failed: %d", status)
	}
	other := e.connectRouter(second)
	complete := e.startWake(access, routersPath+"/wake", map[string]string{"mac": "AA-BB-CC-DD-EE-FF"})
	request := readJSON(t, ws)
	if request["type"] != "wol_request" || request["mac"] != target {
		t.Fatalf("wrong wake target %v", request)
	}
	// A different socket cannot discharge the request, even if it knows the ID.
	sendJSON(t, other, map[string]any{"type": "wol_result", "request_id": request["request_id"], "status": "sent", "packets_sent": 99})
	sendJSON(t, other, map[string]any{"type": "lan_hosts", "hosts": []any{}})
	if msg := readJSON(t, other); msg["type"] != "lan_hosts_ack" {
		t.Fatalf("router without matching MAC received %v", msg)
	}
	sendJSON(t, ws, map[string]any{"type": "wol_result", "request_id": request["request_id"], "status": "sent", "packets_sent": 5})
	if result := complete(200); result["router_id"] != id || result["router_name"] != "Home" || result["request_id"] != request["request_id"] || result["mac"] != target || result["status"] != "sent" || result["packets_sent"] != float64(5) {
		t.Fatalf("wrong remote wake response %v", result)
	}

	// A missing MAC fans out, and a send failure on one router cannot mask success.
	const missing = "02:02:03:04:05:06"
	complete = e.startWake(access, routersPath+"/wake", map[string]string{"mac": missing})
	a, b := readJSON(t, ws), readJSON(t, other)
	if a["mac"] != missing || b["mac"] != missing || a["request_id"] == b["request_id"] {
		t.Fatalf("incorrect fallback fanout: %v %v", a, b)
	}
	sendJSON(t, ws, map[string]any{"type": "wol_result", "request_id": a["request_id"], "status": "failed"})
	sendJSON(t, other, map[string]any{"type": "wol_result", "request_id": b["request_id"], "status": "sent", "packets_sent": 1})
	if result := complete(200); result["router_id"] != second["router_id"] {
		t.Fatalf("unexpected fallback acknowledgement %v", result)
	}
	complete = e.startWake(access, devicePath+"/wake", wake)
	request = readJSON(t, ws)
	sendJSON(t, ws, map[string]any{"type": "wol_result", "request_id": request["request_id"], "status": "failed"})
	if result := complete(502); result["error"] != "wake_failed" {
		t.Fatalf("failed send acknowledged as success: %v", result)
	}
}

func TestRouterOwnerIsolationAndRevocation(t *testing.T) {
	e := newTestEnv(t)
	owner, guest := e.routerAccount("alice"), e.routerAccount("bob")
	body := map[string]string{"identity": "office"}
	status, binding := e.httpJSON("POST", routersPath, owner, body)
	if status != 201 {
		t.Fatalf("direct registration status %d", status)
	}
	ws := e.connectRouter(binding)
	path := routersPath+"/"+binding["router_id"].(string)
	if status, list := e.httpJSON("GET", routersPath, guest, nil); status != 200 || len(list["routers"].([]any)) != 0 {
		t.Fatal("router listed for another account")
	}
	for _, tc := range []struct{method, path, bearer, mac string; want int}{
		{"POST", path+"/wake", guest, "aa:11:22:33:44:55", 404},
		{"POST", routersPath+"/wake", guest, "aa:11:22:33:44:55", 503},
		{"POST", routersPath+"/wake", "", "aa:11:22:33:44:55", 401},
		{"POST", path+"/wake", owner, "ff:ff:ff:ff:ff:ff", 400},
		{"DELETE", path, guest, "", 404},
	} {
		if status, _ := e.httpJSON(tc.method, tc.path, tc.bearer, map[string]string{"mac": tc.mac}); status != tc.want {
			t.Errorf("%s %s returned %d, want %d", tc.method, tc.path, status, tc.want)
		}
	}
	status, replacement := e.httpJSON("POST", routersPath, owner, body)
	if status != 201 || replacement["router_id"] != binding["router_id"] {
		t.Fatal("credential rotation lost router identity")
	}
	_ = ws.SetReadDeadline(time.Now().Add(time.Second))
	if _, _, err := ws.ReadMessage(); err == nil || e.hub.IsRouterOnline(binding["router_id"].(string)) {
		t.Fatal("rotation left previous socket online")
	}
	e.rejectRouterToken(binding["token"].(string))
	ws = e.connectRouter(replacement)
	complete := e.startWake(owner, path+"/wake", map[string]string{"mac": "aa:11:22:33:44:55"})
	if msg := readJSON(t, ws); msg["type"] != "wol_request" {
		t.Fatalf("unexpected explicit wake message %v", msg)
	}
	if status, _ := e.httpJSON("DELETE", path, owner, nil); status != 200 {
		t.Fatalf("unbind returned %d", status)
	}
	if result := complete(503); result["error"] != "router_offline" {
		t.Fatalf("unbind did not release pending wake: %v", result)
	}
	e.rejectRouterToken(replacement["token"].(string))
}

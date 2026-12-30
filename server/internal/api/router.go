package api

import (
	"encoding/json"
	"net"
	"net/http"
	"strings"
	"time"

	"github.com/R0smontis/farlink/server/internal/config"
	"github.com/R0smontis/farlink/server/internal/signal"
	"github.com/R0smontis/farlink/server/internal/store"
)

// Server wires HTTP/HTTPS API endpoints and WebSocket signaling onto one handler.
type Server struct {
	cfg     config.Config
	store   *store.Store
	hub     *signal.Hub
	limiter *signal.AuthRateLimiter
	mux     *http.ServeMux
}

func NewServer(cfg config.Config, st *store.Store, hub *signal.Hub) *Server {
	cfg.ApplyDefaults()
	s := &Server{
		cfg:     cfg,
		store:   st,
		hub:     hub,
		limiter: signal.NewAuthRateLimiter(cfg.AuthMaxFailures, time.Duration(cfg.AuthWindowSec)*time.Second, time.Duration(cfg.AuthBlockSec)*time.Second),
		mux:     http.NewServeMux(),
	}
	s.registerRoutes()
	return s
}

func (s *Server) Handler() http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path == "/router/ws" {
			s.hub.ServeRouterWS(w, r)
			return
		}
		if isWebSocketUpgrade(r) {
			s.hub.ServeWS(w, r)
			return
		}
		s.mux.ServeHTTP(w, r)
	})
}

func isWebSocketUpgrade(r *http.Request) bool {
	if !strings.EqualFold(r.Header.Get("Upgrade"), "websocket") {
		return false
	}
	for _, token := range strings.Split(r.Header.Get("Connection"), ",") {
		if strings.EqualFold(strings.TrimSpace(token), "upgrade") {
			return true
		}
	}
	return false
}

func (s *Server) registerRoutes() {
	s.mux.HandleFunc("GET /", s.handleRoot)
	s.mux.HandleFunc("GET /stats", s.handleStats)
	s.mux.HandleFunc("GET /healthz", s.handleHealth)

	// Private self-hosted account auth (invite-only / admin-created)
	s.mux.HandleFunc("POST /api/v1/auth/register", s.handleRegister)
	s.mux.HandleFunc("POST /api/v1/auth/login", s.handleLogin)
	s.mux.HandleFunc("POST /api/v1/auth/refresh", s.handleRefresh)
	s.mux.HandleFunc("POST /api/v1/auth/logout", s.handleLogout)
	s.mux.HandleFunc("GET /api/v1/auth/me", s.handleMe)
	s.mux.HandleFunc("POST /api/v1/auth/totp/setup", s.handleTOTPSetup)
	s.mux.HandleFunc("POST /api/v1/auth/totp/confirm", s.handleTOTPConfirm)
	s.mux.HandleFunc("POST /api/v1/auth/totp/disable", s.handleTOTPDisable)

	// OpenWrt router bindings and remote Wake-on-LAN
	s.mux.HandleFunc("GET /api/v1/routers", s.handleListRouters)
	s.mux.HandleFunc("POST /api/v1/routers", s.handleRegisterRouter)
	s.mux.HandleFunc("POST /api/v1/routers/bind-code", s.handleRouterBindCode)
	s.mux.HandleFunc("POST /api/v1/routers/bind", s.handleRedeemRouterCode)
	s.mux.HandleFunc("POST /api/v1/routers/wake", s.handleWakeRouter)
	s.mux.HandleFunc("PUT /api/v1/devices/{device_id}/router-wake", s.handleWakeApproval)
	s.mux.HandleFunc("POST /api/v1/routers/{router_id}/wake", s.handleWakeRouter)
	s.mux.HandleFunc("DELETE /api/v1/routers/{router_id}", s.handleDeleteRouter)

	// Cloud device sync & Auto-Mesh trust
	s.mux.HandleFunc("GET /api/v1/devices", s.handleListDevices)
	s.mux.HandleFunc("PUT /api/v1/account/control-policy", s.handleControlPolicy)
	s.mux.HandleFunc("GET /api/v1/devices/trust-mesh", s.handleTrustMesh)
	s.mux.HandleFunc("PUT /api/v1/devices/{device_id}", s.handleUpdateDevice)
	s.mux.HandleFunc("DELETE /api/v1/devices/{device_id}", s.handleDeleteDevice)

	// Cloud synced custom groups
	s.mux.HandleFunc("GET /api/v1/groups", s.handleListGroups)
	s.mux.HandleFunc("POST /api/v1/groups", s.handleCreateGroup)
	s.mux.HandleFunc("PUT /api/v1/groups/{group_id}", s.handleUpdateGroup)
	s.mux.HandleFunc("DELETE /api/v1/groups/{group_id}", s.handleDeleteGroup)
}

func (s *Server) handleRoot(w http.ResponseWriter, r *http.Request) {
	if r.URL.Path != "/" {
		writeError(w, http.StatusNotFound, "not_found", "Not found")
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"server_version":    config.ServerVersion,
		"capabilities":      []string{"presence_v2", "account_sync_v1", "auto_mesh_v1", "router_wol_v1", "router_wake_assignment_v1"},
		"presence_version":  2,
		"account_api":       true,
		"registration_mode": s.cfg.RegistrationMode,
	})
}

func (s *Server) handleStats(w http.ResponseWriter, r *http.Request) {
	writeJSON(w, http.StatusOK, s.hub.Stats())
}

func (s *Server) handleHealth(w http.ResponseWriter, r *http.Request) {
	writeJSON(w, http.StatusOK, map[string]any{
		"ok":             true,
		"server_version": config.ServerVersion,
	})
}

func clientIP(r *http.Request) string {
	host, _, err := net.SplitHostPort(r.RemoteAddr)
	if err == nil {
		return host
	}
	return r.RemoteAddr
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.Header().Set("Cache-Control", "no-store")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(v)
}

func writeError(w http.ResponseWriter, status int, code, message string) {
	writeJSON(w, status, map[string]any{
		"error":   code,
		"message": message,
	})
}

func decodeJSON(r *http.Request, dst any) error {
	dec := json.NewDecoder(http.MaxBytesReader(nil, r.Body, 1<<20))
	return dec.Decode(dst)
}

func (s *Server) requireAuth(w http.ResponseWriter, r *http.Request) (*store.User, *store.UserSession, bool) {
	authHdr := strings.TrimSpace(r.Header.Get("Authorization"))
	if !strings.HasPrefix(authHdr, "Bearer ") {
		writeError(w, http.StatusUnauthorized, "unauthorized", "Missing bearer token")
		return nil, nil, false
	}
	tok := strings.TrimSpace(strings.TrimPrefix(authHdr, "Bearer "))
	user, sess, err := s.store.AuthenticateAccessToken(tok, time.Now())
	if err != nil {
		writeError(w, http.StatusUnauthorized, "unauthorized", "Invalid or expired access token")
		return nil, nil, false
	}
	return user, sess, true
}

package api

import (
	"context"
	"errors"
	"net/http"
	"strings"
	"time"

	"github.com/R0smontis/farlink/server/internal/signal"
	"github.com/R0smontis/farlink/server/internal/store"
)

func (s *Server) handleRouterBindCode(w http.ResponseWriter, r *http.Request) {
	user, _, ok := s.requireAuth(w, r)
	if !ok {
		return
	}
	code, expires, err := s.store.CreateRouterBindCode(user.ID, time.Now())
	if err != nil {
		writeError(w, http.StatusInternalServerError, "db_error", "Failed to issue pairing code")
		return
	}
	writeJSON(w, http.StatusCreated, map[string]any{"code": code, "expires_at": expires})
}

func (s *Server) handleRedeemRouterCode(w http.ResponseWriter, r *http.Request) {
	if allowed, _ := s.limiter.Check("router|"+clientIP(r), time.Now()); !allowed {
		writeError(w, http.StatusTooManyRequests, "rate_limited", "Too many pairing attempts")
		return
	}
	s.registerRouter(w, r, 0)
}

func (s *Server) handleRegisterRouter(w http.ResponseWriter, r *http.Request) {
	user, _, ok := s.requireAuth(w, r)
	if !ok {
		return
	}
	s.registerRouter(w, r, user.ID)
}

func (s *Server) registerRouter(w http.ResponseWriter, r *http.Request, userID int64) {
	var req struct {
		Code     string `json:"code"`
		Identity string `json:"identity"`
		Name     string `json:"name"`
		LANMAC   string `json:"lan_mac"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "invalid_json", "Invalid request body")
		return
	}
	id, token, err := s.store.RegisterRouter(userID, req.Code, req.Identity, req.Name, req.LANMAC, time.Now())
	if errors.Is(err, store.ErrNotFound) {
		s.limiter.RecordFailure("router|"+clientIP(r), time.Now())
		writeError(w, http.StatusUnauthorized, "invalid_code", "Invalid or expired pairing code")
		return
	}
	if errors.Is(err, store.ErrInvalidRouter) {
		writeError(w, http.StatusBadRequest, "invalid_router", err.Error())
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "db_error", "Failed to register router")
		return
	}
	s.hub.DisconnectRevokedRouter(id)
	scheme := "ws"
	if r.TLS != nil || strings.EqualFold(r.Header.Get("X-Forwarded-Proto"), "https") {
		scheme = "wss"
	}
	writeJSON(w, http.StatusCreated, map[string]string{
		"router_id": id,
		"token":     token,
		"ws_url":    scheme + "://" + r.Host + "/router/ws",
	})
}

func (s *Server) handleListRouters(w http.ResponseWriter, r *http.Request) {
	user, _, ok := s.requireAuth(w, r)
	if !ok {
		return
	}
	routers, err := s.store.ListRouters(user.ID)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "db_error", "Failed to list routers")
		return
	}
	_, online, err := s.onlineWakeRouters(user.ID)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "db_error", "Failed to query router status")
		return
	}
	for i := range routers {
		routers[i].Online = s.hub.IsRouterOnline(routers[i].ID)
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"routers":             routers,
		"router_online":       online > 0,
		"online_router_count": online,
	})
}

func (s *Server) handleDeleteRouter(w http.ResponseWriter, r *http.Request) {
	user, _, ok := s.requireAuth(w, r)
	if !ok {
		return
	}
	routerID := r.PathValue("router_id")
	if err := s.store.DeleteRouter(user.ID, routerID); err != nil {
		if errors.Is(err, store.ErrNotFound) {
			writeError(w, http.StatusNotFound, "not_found", "Router not found")
			return
		}
		writeError(w, http.StatusInternalServerError, "db_error", "Failed to unbind router")
		return
	}
	s.hub.DisconnectRevokedRouter(routerID)
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "router_id": routerID})
}

func (s *Server) handleWakeRouter(w http.ResponseWriter, r *http.Request) {
	user, _, ok := s.requireAuth(w, r)
	if !ok {
		return
	}
	var req struct {
		MAC      string `json:"mac"`
		DeviceID string `json:"device_id"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "invalid_json", "Invalid request body")
		return
	}
	if deviceID := strings.TrimSpace(req.DeviceID); strings.TrimSpace(req.MAC) == "" && deviceID != "" {
		device, err := s.store.GetAccountDevice(user.ID, deviceID)
		if errors.Is(err, store.ErrNotFound) {
			writeError(w, http.StatusNotFound, "not_found", "Device not found")
			return
		}
		if err != nil {
			writeError(w, http.StatusInternalServerError, "db_error", "Failed to query device")
			return
		}
		req.MAC = device.WakeMAC
		if req.MAC == "" {
			devices := []store.AccountDevice{*device}
			if err := s.store.EnrichWakeMACs(user.ID, devices); err != nil {
				writeError(w, http.StatusInternalServerError, "db_error", "Failed to query LAN hosts")
				return
			}
			req.MAC = devices[0].WakeMAC
		}
		if req.MAC == "" {
			writeError(w, http.StatusNotFound, "wake_mac_unknown", "No wake MAC is known for this device")
			return
		}
	}
	mac := store.RouterMAC(req.MAC)
	if mac == "" {
		writeError(w, http.StatusBadRequest, "invalid_mac", "An individual Ethernet MAC address is required")
		return
	}
	id := r.PathValue("router_id")
	candidates, err := s.store.WakeCandidatesForDevice(user.ID, id, mac, strings.TrimSpace(req.DeviceID))
	if err != nil {
		writeError(w, http.StatusInternalServerError, "db_error", "Failed to query routers")
		return
	}
	if id != "" && len(candidates) == 0 {
		writeError(w, http.StatusNotFound, "not_found", "Router not found")
		return
	}
	ctx, cancel := context.WithTimeout(r.Context(), 8*time.Second)
	defer cancel()
	result, err := s.hub.WakeRouters(ctx, candidates, mac)
	switch {
	case err == nil:
		candidate := candidates[result.RouterID]
		if candidate.AssignmentID != "" {
			result.RouterID = "" // authorization does not disclose the pairing account's router
		}
		writeJSON(w, http.StatusOK, struct {
			signal.RouterWakeResult
			RouterName string `json:"router_name"`
		}{result, candidate.Name})
	case errors.Is(err, signal.ErrRouterOffline):
		writeError(w, http.StatusServiceUnavailable, "router_offline", "No bound router is online")
	case errors.Is(err, context.DeadlineExceeded):
		writeError(w, http.StatusGatewayTimeout, "wake_timeout", "Router did not acknowledge the wake request")
	default:
		writeError(w, http.StatusBadGateway, "wake_failed", "Router failed to send the Wake-on-LAN packet")
	}
}

// Only aggregate presence includes per-device routes. The managed router list
// and host details are still available only to the account that paired it.
func (s *Server) onlineWakeRouters(userID int64) ([]string, int, error) {
	ids, err := s.store.RouterIDs(userID)
	if err != nil {
		return nil, 0, err
	}
	online := 0
	for _, id := range ids {
		if s.hub.IsRouterOnline(id) {
			online++
		}
	}
	return ids, online, nil
}

func (s *Server) handleWakeApproval(w http.ResponseWriter, r *http.Request) {
	user, _, ok := s.requireAuth(w, r)
	if !ok {
		return
	}
	var req struct {
		RequestID string `json:"request_id"`
		MAC       string `json:"mac"`
		Allow     *bool  `json:"allow"`
	}
	if decodeJSON(r, &req) != nil || req.Allow == nil || store.RouterMAC(req.MAC) == "" || req.RequestID == "" {
		writeError(w, http.StatusBadRequest, "invalid_request", "Expected a wake request ID, MAC and allow flag")
		return
	}
	err := s.store.SetWakeApproval(user.ID, r.PathValue("device_id"), req.MAC, req.RequestID, *req.Allow)
	if errors.Is(err, store.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "No matching device and wake request")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "db_error", "Failed to save wake authorization")
		return
	}
	writeJSON(w, http.StatusOK, map[string]bool{"ok": true})
}

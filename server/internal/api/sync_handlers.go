package api

import (
	"errors"
	"net/http"
	"strconv"
	"time"

	"github.com/R0smontis/farlink/server/internal/store"
)

type updateDeviceRequest struct {
	HostName         *string   `json:"host_name,omitempty"`
	WakeMAC          *string   `json:"wake_mac,omitempty"`
	QuickLaunchJSON  *string   `json:"quick_launch_json,omitempty"`
	DeviceInfoJSON   *string   `json:"device_info_json,omitempty"`
	Alias            *string   `json:"alias,omitempty"`
	Platform         *string   `json:"platform,omitempty"`
	Groups           *[]string `json:"groups,omitempty"`
	AutoTrustEnabled *bool     `json:"auto_trust_enabled,omitempty"`
}

type groupRequest struct {
	Name      string `json:"name"`
	SortOrder int    `json:"sort_order"`
}

func (s *Server) handleListDevices(w http.ResponseWriter, r *http.Request) {
	user, _, ok := s.requireAuth(w, r)
	if !ok {
		return
	}
	devices, err := s.store.ListAccountDevices(user.ID)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "db_error", "Failed to list devices")
		return
	}
	for i := range devices {
		devices[i].Online = s.hub.IsOnline(devices[i].DeviceID)
	}
	ids, err := s.store.RouterIDs(user.ID)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "db_error", "Failed to query routers")
		return
	}
	online := 0
	for _, id := range ids {
		if s.hub.IsRouterOnline(id) {
			online++
		}
	}
	if len(ids) > 0 {
		// The authenticated roster remains usable if a LAN snapshot is unavailable.
		_ = s.store.EnrichWakeMACs(user.ID, devices)
	}
	policy, err := s.store.ControlPolicy(user.ID)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "db_error", "Failed to query control policy")
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"control_policy":      policy,
		"devices":             devices,
		"router_online":       online > 0,
		"online_router_count": online,
	})
}

func (s *Server) handleControlPolicy(w http.ResponseWriter, r *http.Request) {
	user, _, ok := s.requireAuth(w, r)
	if !ok {
		return
	}
	var req struct {
		Allow    *bool  `json:"allow_multi_control"`
		Revision *int64 `json:"revision"`
	}
	if decodeJSON(r, &req) != nil || req.Allow == nil || req.Revision == nil || *req.Revision < 0 || *req.Revision >= 1<<53 {
		writeError(w, http.StatusBadRequest, "invalid_policy", "Expected control policy and revision")
		return
	}
	policy, saved, err := s.store.SetControlPolicy(user.ID, *req.Allow, *req.Revision)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "db_error", "Failed to save control policy")
		return
	}
	if !saved {
		writeError(w, http.StatusConflict, "stale_control_policy", "Reload the account settings before changing them")
		return
	}
	// Only the authenticated devices API supplies the setting. A notification
	// invalidates a cache and cannot itself enable concurrent control.
	s.hub.NotifyAccountEvent(user.ID, map[string]any{"type": "account_control_policy_changed"}, "", "")
	writeJSON(w, http.StatusOK, policy)
}

func (s *Server) handleTrustMesh(w http.ResponseWriter, r *http.Request) {
	user, sess, ok := s.requireAuth(w, r)
	if !ok {
		return
	}
	selfDev, err := s.store.GetAccountDevice(user.ID, sess.DeviceID)
	if err != nil || selfDev.PublicKey != sess.PublicKey {
		writeError(w, http.StatusNotFound, "device_not_bound", "Current device is not bound to this account")
		return
	}
	peers := []store.AccountDevice{}
	if selfDev.AutoTrustEnabled {
		peers, err = s.store.ListTrustMeshPeers(user.ID, sess.DeviceID)
		if err != nil {
			writeError(w, http.StatusInternalServerError, "db_error", "Failed to query trust mesh")
			return
		}
	}
	for i := range peers {
		peers[i].Online = s.hub.IsOnline(peers[i].DeviceID)
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"self_auto_trust_enabled": selfDev.AutoTrustEnabled,
		"peers":                   peers,
	})
}

func (s *Server) handleUpdateDevice(w http.ResponseWriter, r *http.Request) {
	user, session, ok := s.requireAuth(w, r)
	if !ok {
		return
	}
	deviceID := r.PathValue("device_id")
	var req updateDeviceRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "invalid_json", "Invalid request body")
		return
	}
	if req.AutoTrustEnabled != nil && *req.AutoTrustEnabled && deviceID != session.DeviceID {
		writeError(w, http.StatusForbidden, "local_device_required", "Enable account trust on that device")
		return
	}
	updated, err := s.store.UpdateAccountDevice(user.ID, deviceID, store.AccountDevicePatch{
		HostName:         req.HostName,
		WakeMAC:          req.WakeMAC,
		QuickLaunchJSON:  req.QuickLaunchJSON,
		DeviceInfoJSON:   req.DeviceInfoJSON,
		Alias:            req.Alias,
		Platform:         req.Platform,
		Groups:           req.Groups,
		AutoTrustEnabled: req.AutoTrustEnabled,
	}, time.Now())
	if err != nil {
		if errors.Is(err, store.ErrInvalidWakeMAC) {
			writeError(w, http.StatusBadRequest, "invalid_mac", err.Error())
			return
		}
		if errors.Is(err, store.ErrNotFound) {
			writeError(w, http.StatusNotFound, "not_found", "Device not found")
			return
		}
		writeError(w, http.StatusInternalServerError, "db_error", "Failed to update device")
		return
	}
	updated.Online = s.hub.IsOnline(updated.DeviceID)

	s.notifyDeviceUpdated(user.ID, updated)
	writeJSON(w, http.StatusOK, map[string]any{
		"device": updated,
	})
}

func (s *Server) notifyDeviceUpdated(userID int64, device *store.AccountDevice) {
	s.hub.NotifyAccountEvent(userID, map[string]any{
		"type":   "account_device_updated",
		"device": device,
	}, "", "")
}

func (s *Server) handleDeleteDevice(w http.ResponseWriter, r *http.Request) {
	user, _, ok := s.requireAuth(w, r)
	if !ok {
		return
	}
	deviceID := r.PathValue("device_id")
	removed, err := s.store.DeleteAccountDevice(user.ID, deviceID)
	if err != nil {
		if errors.Is(err, store.ErrNotFound) {
			writeError(w, http.StatusNotFound, "not_found", "Device not found")
			return
		}
		writeError(w, http.StatusInternalServerError, "db_error", "Failed to revoke device")
		return
	}

	s.hub.NotifyDeviceUnbound(*removed, "revoked", "")

	writeJSON(w, http.StatusOK, map[string]any{
		"ok":        true,
		"device_id": removed.DeviceID,
	})
}

func (s *Server) handleListGroups(w http.ResponseWriter, r *http.Request) {
	user, _, ok := s.requireAuth(w, r)
	if !ok {
		return
	}
	groups, err := s.store.ListAccountGroups(user.ID)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "db_error", "Failed to list groups")
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"groups": groups})
}

func (s *Server) handleCreateGroup(w http.ResponseWriter, r *http.Request) {
	user, _, ok := s.requireAuth(w, r)
	if !ok {
		return
	}
	var req groupRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "invalid_json", "Invalid request body")
		return
	}
	g, err := s.store.CreateAccountGroup(user.ID, req.Name, req.SortOrder, time.Now())
	if err != nil {
		if errors.Is(err, store.ErrConflict) {
			writeError(w, http.StatusConflict, "group_exists", "Group name already exists")
			return
		}
		writeError(w, http.StatusBadRequest, "invalid_group", err.Error())
		return
	}
	writeJSON(w, http.StatusCreated, map[string]any{"group": g})
}

func (s *Server) handleUpdateGroup(w http.ResponseWriter, r *http.Request) {
	user, _, ok := s.requireAuth(w, r)
	if !ok {
		return
	}
	groupID, err := strconv.ParseInt(r.PathValue("group_id"), 10, 64)
	if err != nil {
		writeError(w, http.StatusBadRequest, "invalid_id", "Invalid group id")
		return
	}
	var req groupRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "invalid_json", "Invalid request body")
		return
	}
	g, err := s.store.UpdateAccountGroup(user.ID, groupID, req.Name, req.SortOrder, time.Now())
	if err != nil {
		if errors.Is(err, store.ErrNotFound) {
			writeError(w, http.StatusNotFound, "not_found", "Group not found")
			return
		}
		if errors.Is(err, store.ErrConflict) {
			writeError(w, http.StatusConflict, "group_exists", "Group name already exists")
			return
		}
		writeError(w, http.StatusBadRequest, "invalid_group", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"group": g})
}

func (s *Server) handleDeleteGroup(w http.ResponseWriter, r *http.Request) {
	user, _, ok := s.requireAuth(w, r)
	if !ok {
		return
	}
	groupID, err := strconv.ParseInt(r.PathValue("group_id"), 10, 64)
	if err != nil {
		writeError(w, http.StatusBadRequest, "invalid_id", "Invalid group id")
		return
	}
	if err := s.store.DeleteAccountGroup(user.ID, groupID); err != nil {
		if errors.Is(err, store.ErrNotFound) {
			writeError(w, http.StatusNotFound, "not_found", "Group not found")
			return
		}
		writeError(w, http.StatusInternalServerError, "db_error", "Failed to delete group")
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"ok": true})
}

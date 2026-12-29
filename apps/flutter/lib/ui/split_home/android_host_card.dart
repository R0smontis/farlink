part of 'mobile_home_shell.dart';

const _hostChannel = MethodChannel('cn.farlink.app/host');

// AnimatedSwitcher can keep two copies of the page mounted during navigation.
// Only the first listener installs the handler and the last removes it.
final StreamController<Map<String, dynamic>> _hostChanges =
    StreamController.broadcast(
      sync: true,
      onListen: () {
        _hostChannel.setMethodCallHandler((call) async {
          if (call.method != 'changed') throw MissingPluginException();
          final data = call.arguments;
          if (data is Map) _hostChanges.add(Map<String, dynamic>.from(data));
        });
      },
      onCancel: () => _hostChannel.setMethodCallHandler(null),
    );

class _AndroidHostCard extends ConsumerStatefulWidget {
  const _AndroidHostCard({required this.active});
  final bool active;

  @override
  ConsumerState<_AndroidHostCard> createState() => _AndroidHostCardState();
}

class _AndroidHostCardState extends ConsumerState<_AndroidHostCard>
    with WidgetsBindingObserver {
  late final StreamSubscription<Map<String, dynamic>> _changes;
  Map<String, dynamic>? _status;
  String? _pending, _failure;
  bool _enhanced = false;
  bool _preferHevc = true;
  int _request = 0;
  int _reveal = 0;
  ({bool lan, String password})? _credential;
  Timer? _hideTimer;

  bool get _enabled => _status?['enabled'] == true;
  bool get _waiting => _enabled && _status?['phase'] == 'waiting';

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addObserver(this);
    _changes = _hostChanges.stream.listen(_update);
    unawaited(_run('status'));
  }

  @override
  void didUpdateWidget(_AndroidHostCard oldWidget) {
    super.didUpdateWidget(oldWidget);
    if (!widget.active) _hide();
  }

  @override
  void didChangeDependencies() {
    super.didChangeDependencies();
    if (ModalRoute.isCurrentOf(context) == false) _hide();
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState state) {
    if (state == AppLifecycleState.resumed) {
      unawaited(_run('status'));
    } else {
      setState(_hide);
    }
  }

  @override
  void dispose() {
    _hide();
    unawaited(_changes.cancel());
    WidgetsBinding.instance.removeObserver(this);
    super.dispose();
  }

  void _hide() {
    _reveal++;
    _hideTimer?.cancel();
    _credential = null;
  }

  void _update(Map<String, dynamic> status) {
    // A native transition supersedes an earlier, still pending status reply.
    _request++;
    setState(() {
      final previous = _status;
      _status = status;
      if (status['hevcFailed'] == true && previous?['hevcFailed'] != true) {
        _preferHevc = false;
      }
      if (_enabled ||
          previous?['enabled'] == true ||
          status['canEnhance'] != true) {
        _enhanced = status['enhanced'] == true;
      }
      _pending = null;
      _failure = null;
      if (!_waiting ||
          status['deviceId'] != previous?['deviceId'] ||
          status['lanEndpoint'] != previous?['lanEndpoint']) {
        _hide();
      }
    });
  }

  Future<void> _run(String method) async {
    final request = ++_request;
    if (method != 'status') {
      FocusScope.of(context).unfocus();
      setState(() {
        _hide();
        _pending = method;
      });
    }
    try {
      final status = await _hostChannel.invokeMapMethod<String, dynamic>(
        method,
        (method == 'enable' || method == 'enableEnhanced')
            ? {'hevc': _preferHevc}
            : null,
      );
      if (!mounted || request != _request) return;
      if (status != null) {
        _update(status);
        return;
      }
    } on MissingPluginException {
      // Preview builds have no Android host bridge.
      if (_status == null) return;
    } on PlatformException {
      // Keep the stop action available if a call fails during a session.
    }
    if (!mounted || request != _request) return;
    setState(() {
      _hide();
      _pending = null;
      _failure = '本机被控操作失败，请重试';
    });
  }

  Future<void> _togglePassword(bool lan) async {
    if (!_waiting || !widget.active || _pending != null) return;
    final lifecycle = WidgetsBinding.instance.lifecycleState;
    if (lifecycle != null && lifecycle != AppLifecycleState.resumed) return;
    final showing = _credential?.lan == lan;
    setState(_hide);
    if (showing) return;

    final reveal = _reveal;
    String? password;
    try {
      password = await _hostChannel.invokeMethod<String>('credential', {
        'lan': lan,
      });
    } on PlatformException {
      // Do not echo credential errors or their details.
    } on MissingPluginException {
      return;
    }
    if (!mounted || reveal != _reveal || !_waiting) return;
    final value = password;
    if (value == null || value.isEmpty) {
      ref.read(farlinkControllerProvider.notifier).emitToast('暂时无法查看密码');
      return;
    }
    setState(() => _credential = (lan: lan, password: value));
    _hideTimer = Timer(const Duration(seconds: 15), () => setState(_hide));
  }

  Future<void> _copy(String label, String value) async {
    try {
      await Clipboard.setData(ClipboardData(text: value));
    } on PlatformException {
      if (mounted) {
        ref.read(farlinkControllerProvider.notifier).emitToast('复制失败');
      }
      return;
    }
    if (mounted) {
      ref.read(farlinkControllerProvider.notifier).emitToast('已复制$label');
    }
  }

  Widget _address(AndroidStyle s, {required bool lan}) {
    final label = lan ? '直连地址' : '设备 ID';
    final value = _status?[lan ? 'lanEndpoint' : 'deviceId'] as String? ?? '';
    final passwordLabel = lan ? '直连密码' : ' ID 密码';
    final shown = _credential?.lan == lan;
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        const SizedBox(height: 12),
        Text(
          lan || _status?['signalConnected'] == true ? label : '$label · 信令未连接',
          style: s.text(13, color: s.secondary),
        ),
        if (value.isEmpty)
          Text('暂不可用', style: s.text(14, color: s.secondary))
        else ...[
          Semantics(
            button: true,
            label: '复制$label',
            child: GestureDetector(
              behavior: HitTestBehavior.opaque,
              onTap: () => _copy(label, value),
              child: ConstrainedBox(
                constraints: const BoxConstraints(minHeight: 44),
                child: Row(
                  children: [
                    Expanded(child: Text(value, style: s.text(16))),
                    const SizedBox(width: 8),
                    Icon(LucideIcons.copy, size: 17, color: s.blue),
                  ],
                ),
              ),
            ),
          ),
          Row(
            children: [
              Expanded(
                child: Text(
                  shown ? _credential!.password : '••••••••',
                  style: s.text(15),
                ),
              ),
              _AndroidLink(
                '${shown ? '隐藏' : '查看'}$passwordLabel',
                () => _togglePassword(lan),
              ),
            ],
          ),
        ],
      ],
    );
  }

  @override
  Widget build(BuildContext context) {
    if (_status == null && _failure == null) return const SizedBox.shrink();
    final s = AndroidStyle.of(context);
    final phase = switch (_status?['phase']) {
      'waiting' => '等待连接',
      'prompt' => '等待本机确认',
      'authorizing' => '等待屏幕共享授权',
      'viewing' => '对方正在观看',
      'controlling' => '对方正在控制',
      _ => _status == null ? '状态未知' : '未开启',
    };
    final peer = _status?['peer'] as String? ?? '';
    final error = _failure ?? _status?['error'] as String? ?? '';
    final inputAvailable = _status?['inputAvailable'] == true;
    final inputLabel = _status?['inputLabel'] as String? ?? 'Farlink 远程输入';
    final watchRequested = _status?['watchRequested'] == true;
    final canResume =
        _enabled &&
        _status?['phase'] == 'viewing' &&
        _status?['canResume'] == true &&
        !watchRequested &&
        inputAvailable;
    final viewHint = watchRequested
        ? '本次仅共享画面。对方选择了观看模式。'
        : inputAvailable
        ? '本次仅共享画面。需要控制时，请重新连接并勾选允许操作。'
        : '本次仅共享画面。请停止被控，开启「$inputLabel」后重新连接。';
    final canEnhance = _status?['canEnhance'] == true;
    final ready = _status?['shizukuReady'] == true;
    final hint = s.text(13, color: s.secondary).copyWith(height: 1.42);
    return Container(
      margin: const EdgeInsets.only(top: 12),
      padding: const EdgeInsets.fromLTRB(20, 20, 20, 12),
      decoration: BoxDecoration(
        color: s.surface,
        borderRadius: AndroidStyle.radius,
      ),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          Wrap(
            alignment: WrapAlignment.spaceBetween,
            crossAxisAlignment: WrapCrossAlignment.center,
            spacing: 8,
            children: [
              Text('本机被控', style: s.text(16)),
              Text(
                phase,
                style: s.text(13, color: _enabled ? s.blue : s.secondary),
              ),
            ],
          ),
          const SizedBox(height: 10),
          if (!_enabled || _waiting)
            Text('仅等待本次连接，需在此设备确认和授权屏幕共享，默认仅观看', style: hint),
          if (!_enabled && canEnhance) ...[
            const SizedBox(height: 8),
            Row(
              children: [
                Expanded(child: Text('Shizuku 增强模式', style: s.text(15))),
                ShadSwitch(
                  key: const ValueKey('host-enhancement'),
                  enabled: _pending == null,
                  value: _enhanced,
                  onChanged: (value) => setState(() => _enhanced = value),
                ),
              ],
            ),
            Text(
              !_enhanced
                  ? '普通模式使用系统屏幕共享，最高 60 帧。'
                  : ready
                  ? '连接时需授权 Shizuku 共享整个屏幕，最高 120 帧。'
                  : '请用无线调试启动 Shizuku 13 或更新版本，返回后再开启被控。',
              style: hint,
            ),
          ],
          if (!_enabled) ...[
            const SizedBox(height: 8),
            Row(
              children: [
                Expanded(child: Text('优先 H.265 硬编', style: s.text(15))),
                ShadSwitch(
                  key: const ValueKey('host-hevc'),
                  enabled: _pending == null,
                  value: _preferHevc,
                  onChanged: (value) => setState(() => _preferHevc = value),
                ),
              ],
            ),
            Text('两端支持时使用 H.265，否则使用 H.264。', style: hint),
          ],
          if (_enabled && _enhanced) Text('已选择 Shizuku 增强模式', style: hint),
          if (_status?['phase'] == 'controlling' ||
              _status?['phase'] == 'viewing')
            Text(
              [
                _status?['hevc'] == true ? 'H.265 硬编' : 'H.264',
                if (_status?['audio'] == true) '正在共享设备声音',
              ].join(' · '),
              style: hint,
            ),
          if (_waiting)
            Text('等待期间请保持 Farlink 在前台', style: s.text(13, color: s.blue)),
          if (_enabled && !_waiting && peer.isNotEmpty)
            Text('连接方  $peer', style: hint),
          if (_status?['phase'] == 'controlling')
            Text('此页面不接受远程操作，请返回桌面或切到要操作的应用。', style: hint),
          if (_status?['phase'] == 'viewing' && !canResume)
            Text(viewHint, style: hint),
          if (error.isNotEmpty)
            Text(error, style: s.text(13, color: s.tokens.danger)),
          if (canResume) ...[
            const SizedBox(height: 14),
            ShadButton(
              height: 46,
              enabled: _pending == null && widget.active,
              backgroundColor: s.blue,
              onPressed: () => _run('resumeControl'),
              child: const Text('重新允许控制'),
            ),
          ],
          const SizedBox(height: 14),
          if (_enabled)
            ShadButton.destructive(
              height: 46,
              enabled: _pending != 'stop',
              onPressed: () => _run('stop'),
              child: const Text('停止被控'),
            )
          else
            ShadButton(
              height: 46,
              enabled: _pending == null && (!_enhanced || ready),
              backgroundColor: s.blue,
              onPressed: () => _run(
                _status == null
                    ? 'status'
                    : _enhanced
                    ? 'enableEnhanced'
                    : 'enable',
              ),
              child: Text(_status == null ? '重试' : '开启本次被控'),
            ),
          if (_waiting) ...[_address(s, lan: false), _address(s, lan: true)],
          if (_status != null &&
              (!_enabled || _waiting) &&
              _pending != 'stop') ...[
            const SizedBox(height: 8),
            if (inputAvailable)
              Text('辅助功能已开启，确认连接时可选择允许控制', style: hint)
            else
              Wrap(
                crossAxisAlignment: WrapCrossAlignment.center,
                alignment: WrapAlignment.spaceBetween,
                children: [
                  Text('当前仅可观看。允许操作需开启「$inputLabel」。', style: hint),
                  _AndroidLink('设置辅助功能（可选）', () {
                    if (_pending == null) unawaited(_run('inputSettings'));
                  }),
                ],
              ),
          ],
        ],
      ),
    );
  }
}

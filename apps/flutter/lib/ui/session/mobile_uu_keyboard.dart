import 'dart:async';

import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../theme/farlink_theme.dart';

enum _KeyboardTab { ime, shortcuts, fullKeyboard }

/// UU Remote-style 3-tab mobile keyboard panel (`输入法` / `快捷键` / `电脑键盘`)
/// supporting both Windows and macOS remote hosts.
class MobileUuKeyboardPanel extends StatefulWidget {
  const MobileUuKeyboardPanel({
    super.key,
    required this.isMacHost,
    this.android = false,
    required this.accent,
    required this.onSendKey,
    required this.onSendText,
    required this.onClose,
  });

  static const imeBarHeight = 41.0;
  final bool isMacHost;
  final bool android;
  final Color accent;
  final void Function(int vkCode, bool isDown) onSendKey;
  final void Function(String text) onSendText;
  final VoidCallback onClose;

  @override
  State<MobileUuKeyboardPanel> createState() => _MobileUuKeyboardPanelState();
}

class _MobileUuKeyboardPanelState extends State<MobileUuKeyboardPanel>
    with WidgetsBindingObserver {
  static const _panelBg = Color(0xF0151820);
  static const _tabBarBg = Color(0xFF232732);
  static const _keyBg = Color(0xFF2D323E);
  static const _keyText = Color(0xFFF3F4F6);
  static const _muted = Color(0xFF9CA3AF);

  late _KeyboardTab _tab = widget.android
      ? _KeyboardTab.ime
      : _KeyboardTab.fullKeyboard;
  bool get _androidIme => widget.android && _tab == _KeyboardTab.ime;
  _RemoteImeClient? _client;
  bool _imeVisible = false;
  bool _comboMode = false;
  int _pageIndex = 0;
  final Set<int> _activeModifiers = <int>{};
  final PageController _pageController = PageController();
  final TextEditingController _imeController = TextEditingController();
  final FocusNode _imeFocus = FocusNode();

  @override
  void initState() {
    super.initState();
    if (widget.android) {
      WidgetsBinding.instance.addObserver(this);
      _imeFocus.requestFocus();
    }
  }

  @override
  void dispose() {
    if (widget.android) WidgetsBinding.instance.removeObserver(this);
    _client?.close();
    _releaseAllModifiers();
    _pageController.dispose();
    _imeController.dispose();
    _imeFocus.dispose();
    super.dispose();
  }

  @override
  void didChangeMetrics() {
    if (_client == null) return;
    final visible = View.of(context).viewInsets.bottom > 0;
    // Android Back can hide the IME without detaching the text input client.
    if (_imeVisible && !visible) _closePanel();
    _imeVisible = visible;
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState state) {
    if (state == AppLifecycleState.resumed) return;
    if (_client != null) _closePanel();
    if (_activeModifiers.isNotEmpty) setState(_releaseAllModifiers);
  }

  void _detachIme() {
    _client?.close();
    _client = null;
    _imeFocus.unfocus();
  }

  void _closePanel() {
    if (widget.android) _detachIme();
    widget.onClose();
  }

  void _onImeFocus(bool focused) {
    if (!_androidIme) return;
    if (!focused) {
      if (_client != null) _closePanel();
      return;
    }
    _imeVisible = View.of(context).viewInsets.bottom > 0;
    _client = _RemoteImeClient(
      viewId: View.of(context).viewId,
      sendText: (text) => widget.onSendText(text),
      tapKey: _tapKey,
      onClosed: _closePanel,
    );
  }

  void _selectTab(_KeyboardTab tab) {
    if (widget.android) {
      if (tab == _tab) {
        _client?.show();
        return;
      }
      _releaseAllModifiers();
      if (_androidIme) _detachIme();
    }
    setState(() => _tab = tab);
    if (tab == _KeyboardTab.ime) {
      WidgetsBinding.instance.addPostFrameCallback((_) {
        if (mounted && _tab == _KeyboardTab.ime) _imeFocus.requestFocus();
      });
    } else if (!widget.android) {
      _imeFocus.unfocus();
    }
  }

  void _releaseAllModifiers() {
    for (final code in _activeModifiers.toList()) {
      widget.onSendKey(code, false);
    }
    _activeModifiers.clear();
  }

  void _toggleModifier(int code) {
    setState(() {
      if (_activeModifiers.remove(code)) {
        widget.onSendKey(code, false);
      } else {
        _activeModifiers.add(code);
        widget.onSendKey(code, true);
      }
    });
  }

  void _tapKey(int code, {bool shift = false}) {
    if (shift && !_activeModifiers.contains(0x10)) {
      widget.onSendKey(0x10, true);
    }
    widget.onSendKey(code, true);
    widget.onSendKey(code, false);
    if (shift && !_activeModifiers.contains(0x10)) {
      widget.onSendKey(0x10, false);
    }
    if (!_comboMode && _activeModifiers.isNotEmpty) {
      setState(_releaseAllModifiers);
    }
  }

  void _sendChord(List<int> codes) {
    for (final code in codes) {
      widget.onSendKey(code, true);
    }
    for (final code in codes.reversed) {
      widget.onSendKey(code, false);
    }
  }

  void _commitImeText() {
    final text = _imeController.text;
    if (text.isNotEmpty) {
      widget.onSendText(text);
      _imeController.clear();
    }
  }

  @override
  Widget build(BuildContext context) {
    final mq = MediaQuery.of(context);
    final bottomInset = mq.viewInsets.bottom;
    final panelHeight = _androidIme
        ? MobileUuKeyboardPanel.imeBarHeight + mq.padding.bottom
        : _tab == _KeyboardTab.ime
        ? 112.0
        : (mq.size.height * 0.54).clamp(212.0, 268.0);

    return Positioned(
      left: 0,
      right: 0,
      bottom: bottomInset,
      child: Container(
        key: const ValueKey('mobile-uu-keyboard'),
        height: widget.android
            ? panelHeight.clamp(
                0.0,
                (mq.size.height - bottomInset - mq.padding.top).clamp(
                  41.0,
                  double.infinity,
                ),
              )
            : panelHeight,
        decoration: const BoxDecoration(
          color: _panelBg,
          border: Border(top: BorderSide(color: Color(0x33FFFFFF), width: 0.6)),
        ),
        child: SafeArea(
          top: false,
          bottom: bottomInset == 0,
          child: Column(
            children: [
              if (_androidIme)
                Focus(
                  focusNode: _imeFocus,
                  onFocusChange: _onImeFocus,
                  onKeyEvent: (_, event) =>
                      _client?.handleKey(event) ?? KeyEventResult.ignored,
                  child: _buildTabBar(),
                )
              else ...[
                _buildTabBar(),
                Expanded(
                  child: switch (_tab) {
                    _KeyboardTab.ime => _buildImeBar(),
                    _KeyboardTab.shortcuts => _buildShortcutsGrid(),
                    _KeyboardTab.fullKeyboard => _buildComputerKeyboard(),
                  },
                ),
              ],
            ],
          ),
        ),
      ),
    );
  }

  Widget _buildTabBar() {
    Widget tabItem(_KeyboardTab tab, String label) {
      final selected = _tab == tab;
      return Expanded(
        child: GestureDetector(
          behavior: HitTestBehavior.opaque,
          onTap: () => _selectTab(tab),
          child: widget.android
              ? Center(
                  child: Container(
                    alignment: Alignment.center,
                    constraints: const BoxConstraints(minWidth: 46),
                    width: label.length * 16,
                    decoration: BoxDecoration(
                      border: Border(
                        bottom: BorderSide(
                          width: 2,
                          color: selected
                              ? widget.accent
                              : const Color(0x00000000),
                        ),
                      ),
                    ),
                    child: FittedBox(
                      fit: BoxFit.scaleDown,
                      child: Text(
                        label,
                        style: TextStyle(
                          fontSize: 16,
                          color: selected ? widget.accent : _keyText,
                        ),
                      ),
                    ),
                  ),
                )
              : Container(
                  alignment: Alignment.center,
                  decoration: BoxDecoration(
                    border: Border(
                      bottom: BorderSide(
                        color: selected
                            ? widget.accent
                            : const Color(0x00000000),
                        width: 2.2,
                      ),
                    ),
                  ),
                  child: Text(
                    label,
                    style: TextStyle(
                      fontSize: 13.5,
                      fontWeight: selected ? FontWeight.w600 : FontWeight.w500,
                      color: selected ? widget.accent : _keyText,
                    ),
                  ),
                ),
        ),
      );
    }

    return Container(
      height: 40,
      color: widget.android ? const Color(0xff26272e) : _tabBarBg,
      padding: EdgeInsets.symmetric(
        horizontal: widget.android && MediaQuery.sizeOf(context).width > 640
            ? 54
            : 12,
      ),
      child: Row(
        children: [
          const SizedBox(width: 28),
          tabItem(_KeyboardTab.ime, '输入法'),
          tabItem(_KeyboardTab.shortcuts, '快捷键'),
          tabItem(_KeyboardTab.fullKeyboard, '电脑键盘'),
          GestureDetector(
            behavior: HitTestBehavior.opaque,
            onTap: _closePanel,
            child: Container(
              width: 26,
              height: 26,
              decoration: const BoxDecoration(
                color: Color(0xFFE5E7EB),
                shape: BoxShape.circle,
              ),
              alignment: Alignment.center,
              child: const Icon(
                LucideIcons.x,
                size: 14,
                color: Color(0xFF181C24),
              ),
            ),
          ),
        ],
      ),
    );
  }

  Widget _buildImeBar() {
    return Padding(
      padding: const EdgeInsets.symmetric(horizontal: 14, vertical: 10),
      child: Row(
        children: [
          Expanded(
            child: Container(
              height: 40,
              padding: const EdgeInsets.symmetric(horizontal: 12),
              decoration: BoxDecoration(
                color: _keyBg,
                borderRadius: farlinkFieldRadius,
                border: Border.all(color: const Color(0x33FFFFFF)),
              ),
              alignment: Alignment.centerLeft,
              child: EditableText(
                controller: _imeController,
                focusNode: _imeFocus,
                autofocus: true,
                style: const TextStyle(fontSize: 14, color: _keyText),
                cursorColor: widget.accent,
                backgroundCursorColor: _muted,
                textInputAction: TextInputAction.send,
                onSubmitted: (_) {
                  _commitImeText();
                  _tapKey(0x0D);
                },
              ),
            ),
          ),
          const SizedBox(width: 8),
          _KeyCap(
            label: '发送',
            width: 64,
            height: 40,
            background: widget.accent,
            onTap: _commitImeText,
          ),
          const SizedBox(width: 6),
          _KeyCap(
            label: '退格',
            width: 56,
            height: 40,
            onTap: () => _tapKey(0x08),
          ),
          const SizedBox(width: 6),
          _KeyCap(
            label: '回车',
            width: 56,
            height: 40,
            onTap: () => _tapKey(0x0D),
          ),
        ],
      ),
    );
  }

  Widget _buildShortcutsGrid() {
    // Platform-specific shortcuts matching UU Remote Android2macOS & Android2Windows.
    final shortcuts = widget.isMacHost
        ? const <(String, String, List<int>)>[
            ('Cmd+C', '复制', [0x5B, 0x43]),
            ('Cmd+V', '粘贴', [0x5B, 0x56]),
            ('Cmd+X', '剪切', [0x5B, 0x58]),
            ('Cmd+A', '全选', [0x5B, 0x41]),
            ('Cmd+Z', '撤销', [0x5B, 0x5A]),
            ('Cmd+Tab', '切换应用', [0x5B, 0x09]),
            ('Cmd+Space', '聚焦搜索', [0x5B, 0x20]),
            ('Cmd+S', '保存', [0x5B, 0x53]),
            ('Cmd+F', '查找', [0x5B, 0x46]),
            ('Cmd+W', '关闭窗口', [0x5B, 0x57]),
            ('Cmd+Q', '退出应用', [0x5B, 0x51]),
            ('Cmd+M', '最小化', [0x5B, 0x4D]),
            ('Cmd+H', '隐藏应用', [0x5B, 0x48]),
            ('Ctrl+Cmd+Q', '锁屏', [0x11, 0x5B, 0x51]),
          ]
        : const <(String, String, List<int>)>[
            ('Ctrl+C', '复制', [0x11, 0x43]),
            ('Ctrl+V', '粘贴', [0x11, 0x56]),
            ('Ctrl+X', '剪切', [0x11, 0x58]),
            ('Ctrl+A', '全选', [0x11, 0x41]),
            ('Ctrl+Z', '撤销', [0x11, 0x5A]),
            ('Alt+Tab', '切换窗口', [0x12, 0x09]),
            ('Win+D', '显示桌面', [0x5B, 0x44]),
            ('Ctrl+S', '保存', [0x11, 0x53]),
            ('Ctrl+F', '查找', [0x11, 0x46]),
            ('Alt+F4', '关闭窗口', [0x12, 0x73]),
            ('Ctrl+Shift+Esc', '任务管理器', [0x11, 0x10, 0x1B]),
            ('Win+E', '资源管理器', [0x5B, 0x45]),
            ('Win+L', '锁屏', [0x5B, 0x4C]),
            ('Ctrl+Alt+Del', '安全选项', [0x11, 0x12, 0x2E]),
          ];

    return SingleChildScrollView(
      padding: const EdgeInsets.fromLTRB(10, 8, 10, 8),
      child: Wrap(
        spacing: 8,
        runSpacing: 8,
        children: [
          for (final (combo, title, codes) in shortcuts)
            GestureDetector(
              behavior: HitTestBehavior.opaque,
              onTap: () => _sendChord(codes),
              child: Container(
                width: 108,
                padding: const EdgeInsets.symmetric(horizontal: 8, vertical: 8),
                decoration: BoxDecoration(
                  color: _keyBg,
                  borderRadius: farlinkFieldRadius,
                ),
                child: Column(
                  mainAxisSize: MainAxisSize.min,
                  children: [
                    Text(
                      combo,
                      maxLines: 1,
                      overflow: TextOverflow.ellipsis,
                      style: const TextStyle(
                        fontSize: 12,
                        fontWeight: FontWeight.w600,
                        color: _keyText,
                      ),
                    ),
                    const SizedBox(height: 2),
                    Text(
                      title,
                      maxLines: 1,
                      overflow: TextOverflow.ellipsis,
                      style: const TextStyle(fontSize: 11, color: _muted),
                    ),
                  ],
                ),
              ),
            ),
        ],
      ),
    );
  }

  Widget _buildComputerKeyboard() {
    final modifiers = widget.isMacHost
        ? const <(String, int)>[
            ('Control', 0x11),
            ('Shift', 0x10),
            ('Option', 0x12),
            ('⌘', 0x5B),
          ]
        : const <(String, int)>[
            ('Ctrl', 0x11),
            ('Shift', 0x10),
            ('Alt', 0x12),
            ('Win', 0x5B),
          ];

    final keyboard = Column(
      children: [
        // Top modifier & combo-mode bar
        Padding(
          padding: const EdgeInsets.fromLTRB(10, 6, 10, 4),
          child: Row(
            children: [
              GestureDetector(
                behavior: HitTestBehavior.opaque,
                onTap: () {
                  setState(() {
                    _comboMode = !_comboMode;
                    if (!_comboMode) _releaseAllModifiers();
                  });
                },
                child: Padding(
                  padding: const EdgeInsets.only(right: 8),
                  child: Row(
                    mainAxisSize: MainAxisSize.min,
                    children: [
                      Container(
                        width: 15,
                        height: 15,
                        decoration: BoxDecoration(
                          color: _comboMode
                              ? widget.accent
                              : const Color(0x00000000),
                          borderRadius: BorderRadius.circular(3.5),
                          border: Border.all(
                            color: _comboMode ? widget.accent : _keyText,
                            width: 1.4,
                          ),
                        ),
                        alignment: Alignment.center,
                        child: _comboMode
                            ? const Icon(
                                LucideIcons.check,
                                size: 11,
                                color: Color(0xFFFFFFFF),
                              )
                            : null,
                      ),
                      const SizedBox(width: 6),
                      const Text(
                        '组合键模式',
                        style: TextStyle(fontSize: 12, color: _keyText),
                      ),
                    ],
                  ),
                ),
              ),
              for (final (label, code) in modifiers) ...[
                const SizedBox(width: 6),
                Expanded(
                  child: _KeyCap(
                    label: label,
                    height: 30,
                    background: _activeModifiers.contains(code)
                        ? widget.accent
                        : _keyBg,
                    onTap: () => _toggleModifier(code),
                  ),
                ),
              ],
            ],
          ),
        ),
        Expanded(
          child: PageView(
            controller: _pageController,
            onPageChanged: (i) => setState(() => _pageIndex = i),
            children: [_buildPageAlpha(), _buildPageFunction()],
          ),
        ),
        // Page indicator dots
        Padding(
          padding: const EdgeInsets.only(bottom: 5, top: 2),
          child: Row(
            mainAxisAlignment: MainAxisAlignment.center,
            children: [
              for (var i = 0; i < 2; i++)
                GestureDetector(
                  onTap: () => _pageController.animateToPage(
                    i,
                    duration: const Duration(milliseconds: 180),
                    curve: Curves.easeOut,
                  ),
                  child: Container(
                    width: 16,
                    height: 4,
                    margin: const EdgeInsets.symmetric(horizontal: 4),
                    decoration: BoxDecoration(
                      color: _pageIndex == i
                          ? const Color(0xFFFFFFFF)
                          : const Color(0x55FFFFFF),
                      borderRadius: BorderRadius.circular(2),
                    ),
                  ),
                ),
            ],
          ),
        ),
      ],
    );
    if (!widget.android) return keyboard;
    // During IME dismissal a landscape screen can briefly have room for
    // only the tabs. Keep all rows accessible without expanding the panel.
    return LayoutBuilder(
      builder: (context, bounds) => bounds.maxHeight >= 155
          ? keyboard
          : SingleChildScrollView(
              child: SizedBox(height: 155, child: keyboard),
            ),
    );
  }

  Widget _buildKeyRow(List<(String, int, int, bool)> keys) {
    return Expanded(
      child: Padding(
        padding: const EdgeInsets.symmetric(horizontal: 8, vertical: 2),
        child: Row(
          children: [
            for (var i = 0; i < keys.length; i++) ...[
              if (i > 0) const SizedBox(width: 5),
              Expanded(
                flex: keys[i].$3,
                child: _KeyCap(
                  label: keys[i].$1,
                  onTap: () => _tapKey(keys[i].$2, shift: keys[i].$4),
                ),
              ),
            ],
          ],
        ),
      ),
    );
  }

  Widget _buildPageAlpha() {
    return Column(
      children: [
        _buildKeyRow(const [
          ('1', 0x31, 1, false),
          ('2', 0x32, 1, false),
          ('3', 0x33, 1, false),
          ('4', 0x34, 1, false),
          ('5', 0x35, 1, false),
          ('6', 0x36, 1, false),
          ('7', 0x37, 1, false),
          ('8', 0x38, 1, false),
          ('9', 0x39, 1, false),
          ('0', 0x30, 1, false),
        ]),
        _buildKeyRow(const [
          ('Q', 0x51, 1, false),
          ('W', 0x57, 1, false),
          ('E', 0x45, 1, false),
          ('R', 0x52, 1, false),
          ('T', 0x54, 1, false),
          ('Y', 0x59, 1, false),
          ('U', 0x55, 1, false),
          ('I', 0x49, 1, false),
          ('O', 0x4F, 1, false),
          ('P', 0x50, 1, false),
        ]),
        _buildKeyRow(const [
          ('A', 0x41, 1, false),
          ('S', 0x53, 1, false),
          ('D', 0x44, 1, false),
          ('F', 0x46, 1, false),
          ('G', 0x47, 1, false),
          ('H', 0x48, 1, false),
          ('J', 0x4A, 1, false),
          ('K', 0x4B, 1, false),
          ('L', 0x4C, 1, false),
          ('⌫', 0x08, 1, false),
        ]),
        _buildKeyRow(const [
          ('Z', 0x5A, 1, false),
          ('X', 0x58, 1, false),
          ('C', 0x43, 1, false),
          ('V', 0x56, 1, false),
          ('B', 0x42, 1, false),
          ('N', 0x4E, 1, false),
          ('M', 0x4D, 1, false),
          ('Space', 0x20, 2, false),
          ('Enter', 0x0D, 1, false),
        ]),
      ],
    );
  }

  Widget _buildPageFunction() {
    return Column(
      children: [
        _buildKeyRow(const [
          ('-', 0xBD, 1, false),
          ('=', 0xBB, 1, false),
          ('[', 0xDB, 1, false),
          (']', 0xDD, 1, false),
          ('\\', 0xDC, 1, false),
          (';', 0xBA, 1, false),
          ("'", 0xDE, 1, false),
          (',', 0xBC, 1, false),
          ('.', 0xBE, 1, false),
          ('/', 0xBF, 1, false),
        ]),
        _buildKeyRow(const [
          ('F1', 0x70, 1, false),
          ('F2', 0x71, 1, false),
          ('F3', 0x72, 1, false),
          ('F4', 0x73, 1, false),
          ('PrtScr', 0x2C, 1, false),
          ('ScrLK', 0x91, 1, false),
          ('Pause', 0x13, 1, false),
          ('Esc', 0x1B, 1, false),
          ('Tab', 0x09, 1, false),
          ('~', 0xC0, 1, false),
        ]),
        _buildKeyRow(const [
          ('F5', 0x74, 1, false),
          ('F6', 0x75, 1, false),
          ('F7', 0x76, 1, false),
          ('F8', 0x77, 1, false),
          ('Ins', 0x2D, 1, false),
          ('Home', 0x24, 1, false),
          ('PgUp', 0x21, 1, false),
          ('Caps', 0x14, 1, false),
          ('▲', 0x26, 1, false),
          ('Del', 0x2E, 1, false),
        ]),
        _buildKeyRow(const [
          ('F9', 0x78, 1, false),
          ('F10', 0x79, 1, false),
          ('F11', 0x7A, 1, false),
          ('F12', 0x7B, 1, false),
          ('End', 0x23, 1, false),
          ('PgDn', 0x22, 1, false),
          ('◀', 0x25, 1, false),
          ('▼', 0x28, 1, false),
          ('▶', 0x27, 1, false),
        ]),
      ],
    );
  }
}

/// Connects the system IME directly to the remote caret. There is no local
/// editable, selection toolbar, or second submission step.
class _RemoteImeClient with TextInputClient {
  _RemoteImeClient({
    required int viewId,
    required this.sendText,
    required this.tapKey,
    required this.onClosed,
  }) {
    _connection = TextInput.attach(
      this,
      TextInputConfiguration(
        viewId: viewId,
        inputType: TextInputType.multiline,
        inputAction: TextInputAction.newline,
        autocorrect: false,
        enableIMEPersonalizedLearning: false,
      ),
    );
    _connection.setEditingState(_empty);
    show();
  }

  final ValueChanged<String> sendText;
  final ValueChanged<int> tapKey;
  final VoidCallback onClosed;
  late final TextInputConnection _connection;

  // deleteSurroundingText on an empty Android editable produces no update.
  // Keep one removable character before the local context for that case.
  static const _anchor = '\u200b';
  static const _empty = TextEditingValue(
    text: _anchor,
    selection: TextSelection.collapsed(offset: 1),
  );
  TextEditingValue _value = _empty;
  String _committed = '';
  Timer? _trimContext;

  @override
  TextEditingValue get currentTextEditingValue => _value;

  @override
  AutofillScope? get currentAutofillScope => null;

  void show() {
    if (_connection.attached) _connection.show();
  }

  void close() {
    _trimContext?.cancel();
    _connection.close();
    _value = _empty;
    _committed = '';
  }

  @override
  void connectionClosed() {
    _connection.connectionClosedReceived();
    onClosed();
  }

  void _resetContext() {
    _trimContext?.cancel();
    if (!_connection.attached) return;
    _committed = '';
    _value = _empty;
    _connection.setEditingState(_value);
  }

  bool get _composing =>
      _value.isComposingRangeValid && !_value.composing.isCollapsed;

  @override
  void updateEditingValue(TextEditingValue value) {
    if (!_connection.attached || value == _value) return;
    _trimContext?.cancel();
    final deletedAnchor = value.text.isEmpty && _value.text == _anchor;
    _value = value;
    final prefix = _composing
        ? value.text.substring(0, value.composing.start)
        : value.text;
    final next = prefix.startsWith(_anchor) ? prefix.substring(1) : prefix;
    // A candidate can commit a prefix while the remaining pinyin is still
    // composing. Recomposition of an old word must not erase it prematurely.
    if (_composing && !next.startsWith(_committed)) return;
    if (deletedAnchor) tapKey(0x08);
    if (next != _committed) {
      _replaceSuffix(next);
      _committed = next;
    }
    if (value.text.isEmpty) {
      _resetContext();
    } else if (!_composing && next.length > 512) {
      // Trim only when idle. An immediate reset can replay a long paste
      // if another snapshot of the same edit is already in flight.
      _trimContext = Timer(const Duration(milliseconds: 300), _resetContext);
    }
  }

  void _replaceSuffix(String next) {
    var offset = _committed.length;
    if (!next.startsWith(_committed)) {
      final before = _committed.characters.iterator;
      final after = next.characters.iterator;
      offset = 0;
      while (before.moveNext() &&
          after.moveNext() &&
          before.current == after.current) {
        offset += before.current.length;
      }
      for (final _ in _committed.substring(offset).characters) {
        tapKey(0x08);
      }
    }
    final added = next.substring(offset);
    var start = 0;
    for (final match in RegExp(r'\r\n|[\r\n\t\x08]').allMatches(added)) {
      _sendChunked(added.substring(start, match.start));
      tapKey(switch (match[0]) {
        '\t' => 0x09,
        '\b' => 0x08,
        _ => 0x0D,
      });
      start = match.end;
    }
    _sendChunked(added.substring(start));
  }

  void _sendChunked(String text) {
    // NativeSession.textEdit accepts at most 16 KiB of UTF-8 per command.
    var start = 0;
    while (start < text.length) {
      var end = (start + 4096).clamp(0, text.length);
      if (end < text.length && (text.codeUnitAt(end) & 0xfc00) == 0xdc00) end--;
      sendText(text.substring(start, end));
      start = end;
    }
  }

  // Some Android keyboards send key events instead of editing the buffer.
  // Consume both edges so a handled key cannot also reach the viewport.
  KeyEventResult handleKey(KeyEvent event) {
    final code = switch (event.logicalKey) {
      LogicalKeyboardKey.backspace => 0x08,
      LogicalKeyboardKey.delete => 0x2E,
      LogicalKeyboardKey.enter || LogicalKeyboardKey.numpadEnter => 0x0D,
      LogicalKeyboardKey.space => 0x20,
      LogicalKeyboardKey.tab => 0x09,
      _ => null,
    };
    if (code == null) return KeyEventResult.ignored;
    if (event is! KeyUpEvent &&
        !event.synthesized &&
        !_composing &&
        _connection.attached) {
      tapKey(code);
      _resetContext();
    }
    return KeyEventResult.handled;
  }

  @override
  void performAction(TextInputAction action) {
    if (!_connection.attached || _composing) return;
    tapKey(0x0D);
    _resetContext();
  }

  @override
  void performPrivateCommand(String action, Map<String, dynamic> data) {}

  @override
  void updateFloatingCursor(RawFloatingCursorPoint point) {}

  @override
  void showAutocorrectionPromptRect(int start, int end) {}
}

class _KeyCap extends StatelessWidget {
  const _KeyCap({
    required this.label,
    required this.onTap,
    this.width,
    this.height,
    this.background = const Color(0xFF2D323E),
  });

  final String label;
  final VoidCallback onTap;
  final double? width;
  final double? height;
  final Color background;

  @override
  Widget build(BuildContext context) {
    return GestureDetector(
      behavior: HitTestBehavior.opaque,
      onTap: onTap,
      child: Container(
        width: width,
        height: height,
        decoration: BoxDecoration(
          color: background,
          borderRadius: farlinkButtonRadius,
        ),
        alignment: Alignment.center,
        child: Text(
          label,
          maxLines: 1,
          overflow: TextOverflow.ellipsis,
          style: const TextStyle(
            fontSize: 12.5,
            fontWeight: FontWeight.w500,
            color: Color(0xFFF3F4F6),
          ),
        ),
      ),
    );
  }
}

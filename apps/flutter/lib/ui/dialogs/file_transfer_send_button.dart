part of 'file_transfer_dialog.dart';

/// Native 16 pt macOS artwork. Directions refer to the source pane.
enum FileTransferArrow {
  local('arrowblue'),
  localDisabled('outstop'),
  remote('arrowgreen'),
  remoteDisabled('instop');

  const FileTransferArrow(this._name);
  final String _name;

  String get assetPath => 'assets/home_icons/mac_icon_file_$_name.png';
}

enum _SendState { normal, hover, clicked, disabled }

class _TransferSendButton extends StatefulWidget {
  const _TransferSendButton({
    super.key,
    required this.download,
    required this.selected,
    required this.onPressed,
  });

  final bool download;
  final int selected;
  final VoidCallback? onPressed;

  @override
  State<_TransferSendButton> createState() => _TransferSendButtonState();
}

class _TransferSendButtonState extends State<_TransferSendButton> {
  final _focus = FocusNode();
  bool _hovered = false;
  bool _pressed = false;

  _SendState get _state {
    if (widget.onPressed == null) return _SendState.disabled;
    if (_pressed) return _SendState.clicked;
    return _hovered ? _SendState.hover : _SendState.normal;
  }

  @override
  void dispose() {
    _focus.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final tokens = FarlinkTokens.of(context);
    final chinese = Localizations.localeOf(context).languageCode == 'zh';
    final action = widget.download
        ? (chinese ? '发送到本机' : 'Send to local device')
        : (chinese ? '发送到远端' : 'Send to remote device');
    final count = widget.selected;
    final hint = count == 0
        ? action
        : chinese
        ? '$action（已选 $count 项）'
        : '$action ($count selected)';
    final onPressed = widget.onPressed;
    final enabled = onPressed != null;
    final face = _face(context, tokens, chinese);

    // Keep counts in the tooltip and accessibility label, outside the artwork.
    return Semantics(
      container: true,
      button: true,
      enabled: enabled,
      label: hint,
      onTap: onPressed,
      child: SizedBox(
        width: 68,
        height: 28,
        child: ShadTooltip(
          focusNode: _focus,
          builder: (_) => Text(hint),
          child: CallbackShortcuts(
            bindings: {
              if (enabled)
                for (final key in [
                  LogicalKeyboardKey.enter,
                  LogicalKeyboardKey.numpadEnter,
                  LogicalKeyboardKey.space,
                ])
                  SingleActivator(key, includeRepeats: false): onPressed,
            },
            child: ShadFocusable(
              focusNode: _focus,
              canRequestFocus: enabled,
              builder: (_, focused, child) => DecoratedBox(
                position: DecorationPosition.foreground,
                decoration: BoxDecoration(
                  borderRadius: farlinkButtonRadius,
                  border: focused && enabled
                      ? Border.all(
                          color: tokens.brandBlue,
                          width: 2,
                          strokeAlign: BorderSide.strokeAlignOutside,
                        )
                      : null,
                ),
                child: child,
              ),
              child: ShadGestureDetector(
                behavior: HitTestBehavior.opaque,
                cursor: SystemMouseCursors.basic,
                excludeFromSemantics: true,
                onHoverChange: (value) => setState(() => _hovered = value),
                onTapDown: enabled
                    ? (_) => setState(() => _pressed = true)
                    : null,
                onTapUp: (_) => setState(() => _pressed = false),
                onTapCancel: () => setState(() => _pressed = false),
                onTap: onPressed,
                child: ExcludeSemantics(child: face),
              ),
            ),
          ),
        ),
      ),
    );
  }

  Widget _face(BuildContext context, FarlinkTokens tokens, bool chinese) {
    final state = _state;
    final download = widget.download;
    // The Windows SVGs include the Chinese label as outlines.
    if (defaultTargetPlatform == TargetPlatform.windows && chinese) {
      final source = download ? 'remote' : 'local';
      return flutter_svg.SvgPicture.asset(
        'assets/windows_icons/send_${source}_${state.name}.svg',
        colorMapper: ShadTheme.of(context).brightness == Brightness.dark
            ? const _DarkSendBackground()
            : null,
      );
    }

    final mac = defaultTargetPlatform == TargetPlatform.macOS;
    final disabled = state == _SendState.disabled;
    final ink = disabled
        ? tokens.textMuted
        : mac
        ? tokens.textPrimary
        : tokens.onBrand;
    final arrow = mac
        ? Image.asset(
            switch ((download, disabled)) {
              (false, false) => FileTransferArrow.local,
              (false, true) => FileTransferArrow.localDisabled,
              (true, false) => FileTransferArrow.remote,
              (true, true) => FileTransferArrow.remoteDisabled,
            }.assetPath,
            width: 16,
            height: 16,
            gaplessPlayback: true,
          )
        : Icon(
            download ? LucideIcons.arrowLeft : LucideIcons.arrowRight,
            size: 14,
            color: ink,
          );
    final fill = switch (state) {
      _SendState.disabled => tokens.softButtonBg,
      _SendState.normal => mac ? tokens.workspaceBg : tokens.brandBlue,
      _SendState.hover =>
        mac
            ? tokens.softButtonBg
            : Color.lerp(tokens.brandBlue, tokens.onBrand, .12),
      _SendState.clicked =>
        mac
            ? tokens.softButtonHoverBg
            : Color.lerp(tokens.brandBlue, const Color(0xFF000000), .15),
    };
    return DecoratedBox(
      decoration: BoxDecoration(
        color: fill,
        border: mac || disabled ? Border.all(color: tokens.border) : null,
        borderRadius: farlinkButtonRadius,
      ),
      child: Padding(
        padding: const EdgeInsets.symmetric(horizontal: 6),
        child: Row(
          mainAxisAlignment: MainAxisAlignment.center,
          textDirection: TextDirection.ltr,
          spacing: 4,
          children: [
            if (download) arrow,
            Flexible(
              child: FittedBox(
                fit: BoxFit.scaleDown,
                child: Text(
                  chinese ? '发送' : 'Send',
                  style: TextStyle(
                    fontSize: 13,
                    fontWeight: FontWeight.w400,
                    color: ink,
                  ),
                ),
              ),
            ),
            if (!download) arrow,
          ],
        ),
      ),
    );
  }
}

// Only change the white underlay. The lettering and arrows are white paths.
class _DarkSendBackground extends flutter_svg.ColorMapper {
  const _DarkSendBackground();

  @override
  Color substitute(
    String? id,
    String elementName,
    String attributeName,
    Color color,
  ) =>
      elementName == 'rect' &&
          attributeName == 'fill' &&
          color == const Color(0xFFFFFFFF)
      ? const Color(0xFF414550)
      : color;
}

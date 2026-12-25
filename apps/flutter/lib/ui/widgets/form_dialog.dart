import 'package:flutter/widgets.dart';
import 'package:shadcn_ui/shadcn_ui.dart';

import '../../theme/farlink_theme.dart';
import 'home_icon.dart';

const formBackdrop = Color(0x61121A27);

class FormDialog extends StatelessWidget {
  const FormDialog({
    super.key,
    required this.title,
    this.description,
    required this.child,
    required this.actions,
  });

  final Widget title;
  final Widget? description;
  final Widget child;
  final List<Widget> actions;

  @override
  Widget build(BuildContext context) => ShadDialog(
    closeIcon: const HomeDialogClose(),
    title: title,
    description: description,
    actionsAxis: Axis.vertical,
    actions: [
      Container(
        width: 420,
        padding: const EdgeInsets.only(top: 16),
        decoration: BoxDecoration(
          border: Border(
            top: BorderSide(color: FarlinkTokens.of(context).separator),
          ),
        ),
        child: Row(
          spacing: 8,
          children: [for (final action in actions) Expanded(child: action)],
        ),
      ),
    ],
    child: SizedBox(width: 420, child: child),
  );
}

class PasswordInput extends StatefulWidget {
  const PasswordInput({
    super.key,
    required this.controller,
    this.autofocus = false,
    this.placeholder,
    this.onSubmitted,
    this.onChanged,
  });

  final TextEditingController controller;
  final bool autofocus;
  final Widget? placeholder;
  final ValueChanged<String>? onSubmitted;
  final ValueChanged<String>? onChanged;

  @override
  State<PasswordInput> createState() => _PasswordInputState();
}

class _PasswordInputState extends State<PasswordInput> {
  bool _hidden = true;

  @override
  Widget build(BuildContext context) => ShadInput(
    controller: widget.controller,
    autofocus: widget.autofocus,
    placeholder: widget.placeholder,
    obscureText: _hidden,
    autocorrect: false,
    enableSuggestions: false,
    onSubmitted: widget.onSubmitted,
    onChanged: widget.onChanged,
    trailing: ShadButton.ghost(
      width: 26,
      height: 26,
      size: ShadButtonSize.sm,
      padding: EdgeInsets.zero,
      onPressed: () => setState(() => _hidden = !_hidden),
      child: HomeIcon(
        _hidden ? HomeGlyph.eye : HomeGlyph.eyeOff,
        size: 20,
        semanticLabel: _hidden ? '显示密码' : '隐藏密码',
      ),
    ),
  );
}

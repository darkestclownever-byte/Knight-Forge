import 'package:firebase_auth/firebase_auth.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:google_sign_in/google_sign_in.dart';
import 'package:lichess_mobile/src/model/knight_forge_account.dart';
import 'package:lichess_mobile/src/utils/navigation.dart';
import 'package:lichess_mobile/src/widgets/feedback.dart';
import 'package:lichess_mobile/src/widgets/platform.dart';
import 'package:material_ui/material_ui.dart';

Future<void>? _googleSignInInitialization;

Future<void> _initializeGoogleSignIn() {
  return _googleSignInInitialization ??= GoogleSignIn.instance.initialize();
}

Future<AuthCredential> _googleAuthCredential() async {
  await _initializeGoogleSignIn();
  final account = await GoogleSignIn.instance.authenticate();
  final idToken = account.authentication.idToken;
  if (idToken == null || idToken.isEmpty) {
    throw StateError('Google did not return an ID token. Check the Android OAuth configuration.');
  }
  return GoogleAuthProvider.credential(idToken: idToken);
}

Future<void> _signInWithGoogle(FirebaseAuth auth) async {
  await auth.signInWithCredential(await _googleAuthCredential());
}

String _authErrorMessage(FirebaseAuthException error) {
  return switch (error.code) {
    'invalid-email' => 'Enter a valid email address.',
    'user-disabled' => 'This account has been disabled.',
    'user-not-found' ||
    'wrong-password' ||
    'invalid-credential' => 'Email or password is incorrect.',
    'email-already-in-use' => 'An account already uses this email. Sign in instead.',
    'account-exists-with-different-credential' =>
      'Sign in with this email’s existing method, then link Google from your profile.',
    'credential-already-in-use' =>
      'That sign-in method is already linked to a different Knight Forge account.',
    'provider-already-linked' => 'That sign-in method is already linked to this account.',
    'requires-recent-login' => 'Sign in again before changing your sign-in methods.',
    'weak-password' => 'Choose a stronger password (at least 6 characters).',
    'too-many-requests' => 'Too many attempts. Wait a little and try again.',
    'operation-not-allowed' =>
      'Enable Email/Password and Google in Firebase Authentication.',
    _ => error.message ?? 'Could not sign in to Knight Forge.',
  };
}

class const KnightForgeAccountScreen({super.key}) extends ConsumerWidget {
  static Route<dynamic> buildRoute() {
    return buildScreenRoute(screen: const KnightForgeAccountScreen());
  }

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final auth = ref.watch(knightForgeFirebaseAuthProvider);
    final authState = ref.watch(knightForgeAuthStateProvider);

    return PlatformScaffold(
      appBar: const PlatformAppBar(title: Text('Knight Forge account')),
      body: auth == null
          ? const Center(
              child: Padding(
                padding: EdgeInsets.all(24),
                child: Text(
                  'Firebase sign-in is not available in this app build. '
                  'Use the Knight Forge Android Play build.',
                  textAlign: TextAlign.center,
                ),
              ),
            )
          : switch (authState) {
              AsyncData(:final value) =>
                value == null
                    ? const KnightForgeSignInForm()
                    : KnightForgeSignedInProfile(user: value),
              AsyncError(:final error) => Center(
                child: Padding(
                  padding: const EdgeInsets.all(24),
                  child: Text(error.toString(), textAlign: TextAlign.center),
                ),
              ),
              _ => const Center(child: CircularProgressIndicator.adaptive()),
            },
    );
  }
}

class const KnightForgeSignInForm({super.key}) extends ConsumerStatefulWidget {
  @override
  ConsumerState<KnightForgeSignInForm> createState() => _KnightForgeSignInFormState();
}

class _KnightForgeSignInFormState extends ConsumerState<KnightForgeSignInForm> {
  final _formKey = GlobalKey<FormState>();
  final _displayNameController = TextEditingController();
  final _emailController = TextEditingController();
  final _passwordController = TextEditingController();
  final _confirmPasswordController = TextEditingController();

  bool _creatingAccount = false;
  bool _busy = false;
  bool _showPassword = false;
  String? _error;

  @override
  void dispose() {
    _displayNameController.dispose();
    _emailController.dispose();
    _passwordController.dispose();
    _confirmPasswordController.dispose();
    super.dispose();
  }

  Future<void> _submit() async {
    if (!(_formKey.currentState?.validate() ?? false)) return;
    final auth = ref.read(knightForgeFirebaseAuthProvider);
    if (auth == null) return;

    setState(() {
      _busy = true;
      _error = null;
    });
    try {
      if (_creatingAccount) {
        final credential = await auth.createUserWithEmailAndPassword(
          email: _emailController.text.trim(),
          password: _passwordController.text,
        );
        final displayName = _displayNameController.text.trim();
        final user = credential.user;
        if (user != null) {
          if (displayName.isNotEmpty) await user.updateDisplayName(displayName);
          final repository = ref.read(knightForgeAccountRepositoryProvider);
          if (repository != null) {
            final profile = await repository.getOrCreateProfile(user);
            if (displayName.isNotEmpty && profile.displayName != displayName) {
              await repository.updateDisplayName(user.uid, displayName);
            }
            ref.invalidate(knightForgeProfileProvider(user));
          }
        }
      } else {
        await auth.signInWithEmailAndPassword(
          email: _emailController.text.trim(),
          password: _passwordController.text,
        );
      }
    } on FirebaseAuthException catch (error) {
      if (mounted) setState(() => _error = _authErrorMessage(error));
    } catch (error) {
      if (mounted) setState(() => _error = error.toString());
    } finally {
      if (mounted) setState(() => _busy = false);
    }
  }

  Future<void> _submitGoogle() async {
    final auth = ref.read(knightForgeFirebaseAuthProvider);
    if (auth == null) return;

    setState(() {
      _busy = true;
      _error = null;
    });
    try {
      await _signInWithGoogle(auth);
    } on FirebaseAuthException catch (error) {
      if (mounted) setState(() => _error = _authErrorMessage(error));
    } on GoogleSignInException catch (error) {
      if (error.code != GoogleSignInExceptionCode.canceled && mounted) {
        setState(() => _error = error.toString());
      }
    } catch (error) {
      if (mounted) setState(() => _error = error.toString());
    } finally {
      if (mounted) setState(() => _busy = false);
    }
  }

  @override
  Widget build(BuildContext context) {
    final colors = ColorScheme.of(context);
    return ListView(
      padding: const EdgeInsets.all(20),
      children: [
        const Icon(Icons.shield_outlined, size: 52),
        const SizedBox(height: 12),
        Text(
          'Use a separate Knight Forge account for the personal API and cloud profile. '
          'This does not replace your Lichess sign-in.',
          textAlign: TextAlign.center,
          style: Theme.of(context).textTheme.bodyMedium,
        ),
        const SizedBox(height: 24),
        OutlinedButton.icon(
          onPressed: _busy ? null : _submitGoogle,
          icon: _busy
              ? const SizedBox.square(
                  dimension: 18,
                  child: CircularProgressIndicator.adaptive(strokeWidth: 2),
                )
              : const Icon(Icons.account_circle_outlined),
          label: const Text('Continue with Google'),
        ),
        const Padding(
          padding: EdgeInsets.symmetric(vertical: 12),
          child: Text('Or use email and password', textAlign: TextAlign.center),
        ),
        Form(
          key: _formKey,
          child: Column(
            children: [
              if (_creatingAccount) ...[
                TextFormField(
                  controller: _displayNameController,
                  textCapitalization: TextCapitalization.words,
                  textInputAction: TextInputAction.next,
                  decoration: const InputDecoration(
                    labelText: 'Display name (optional)',
                    prefixIcon: Icon(Icons.badge_outlined),
                  ),
                  validator: (value) {
                    if ((value?.trim().length ?? 0) > 40) return 'Use at most 40 characters.';
                    return null;
                  },
                ),
                const SizedBox(height: 12),
              ],
              TextFormField(
                controller: _emailController,
                keyboardType: TextInputType.emailAddress,
                textInputAction: TextInputAction.next,
                autofillHints: const [AutofillHints.email],
                decoration: const InputDecoration(
                  labelText: 'Email',
                  prefixIcon: Icon(Icons.email_outlined),
                ),
                validator: (value) {
                  final email = value?.trim() ?? '';
                  if (email.isEmpty || !email.contains('@')) return 'Enter a valid email address.';
                  return null;
                },
              ),
              const SizedBox(height: 12),
              TextFormField(
                controller: _passwordController,
                obscureText: !_showPassword,
                textInputAction: _creatingAccount ? TextInputAction.next : TextInputAction.done,
                autofillHints: _creatingAccount
                    ? const [AutofillHints.newPassword]
                    : const [AutofillHints.password],
                decoration: InputDecoration(
                  labelText: 'Password',
                  prefixIcon: const Icon(Icons.lock_outline),
                  suffixIcon: IconButton(
                    tooltip: _showPassword ? 'Hide password' : 'Show password',
                    onPressed: () => setState(() => _showPassword = !_showPassword),
                    icon: Icon(_showPassword ? Icons.visibility_off : Icons.visibility),
                  ),
                ),
                validator: (value) {
                  final password = value ?? '';
                  if (password.length < 6) return 'Password must be at least 6 characters.';
                  return null;
                },
              ),
              if (_creatingAccount) ...[
                const SizedBox(height: 12),
                TextFormField(
                  controller: _confirmPasswordController,
                  obscureText: !_showPassword,
                  textInputAction: TextInputAction.done,
                  decoration: const InputDecoration(
                    labelText: 'Confirm password',
                    prefixIcon: Icon(Icons.lock_reset_outlined),
                  ),
                  validator: (value) {
                    if (value != _passwordController.text) return 'Passwords do not match.';
                    return null;
                  },
                  onFieldSubmitted: (_) => _submit(),
                ),
              ],
            ],
          ),
        ),
        if (_error != null) ...[
          const SizedBox(height: 16),
          Text(
            _error!,
            style: TextStyle(color: colors.error),
            textAlign: TextAlign.center,
          ),
        ],
        const SizedBox(height: 20),
        FilledButton.icon(
          onPressed: _busy ? null : _submit,
          icon: _busy
              ? const SizedBox.square(
                  dimension: 18,
                  child: CircularProgressIndicator.adaptive(strokeWidth: 2),
                )
              : Icon(_creatingAccount ? Icons.person_add_alt_1 : Icons.login),
          label: Text(_creatingAccount ? 'Create account' : 'Sign in'),
        ),
        TextButton(
          onPressed: _busy
              ? null
              : () => setState(() {
                  _creatingAccount = !_creatingAccount;
                  _error = null;
                }),
          child: Text(
            _creatingAccount ? 'Already have an account? Sign in' : 'New here? Create an account',
          ),
        ),
      ],
    );
  }
}

class const KnightForgeSignedInProfile({required this.user, super.key})
    extends ConsumerStatefulWidget {
  final User user;

  @override
  ConsumerState<KnightForgeSignedInProfile> createState() => _KnightForgeSignedInProfileState();
}

class _KnightForgeSignedInProfileState extends ConsumerState<KnightForgeSignedInProfile> {
  final _newPasswordController = TextEditingController();
  final _confirmNewPasswordController = TextEditingController();
  final Set<String> _linkedProviders = {};
  bool _busy = false;
  String? _error;

  @override
  void initState() {
    super.initState();
    _readLinkedProviders();
  }

  @override
  void didUpdateWidget(covariant KnightForgeSignedInProfile oldWidget) {
    super.didUpdateWidget(oldWidget);
    if (!identical(oldWidget.user, widget.user)) _readLinkedProviders();
  }

  void _readLinkedProviders() {
    _linkedProviders
      ..clear()
      ..addAll(widget.user.providerData.map((provider) => provider.providerId));
  }

  @override
  void dispose() {
    _newPasswordController.dispose();
    _confirmNewPasswordController.dispose();
    super.dispose();
  }

  Future<void> _linkGoogle() async {
    setState(() {
      _busy = true;
      _error = null;
    });
    try {
      await widget.user.linkWithCredential(await _googleAuthCredential());
      if (mounted) {
        setState(() => _linkedProviders.add(GoogleAuthProvider.PROVIDER_ID));
        showSnackBar(context, 'Google sign-in linked.', type: SnackBarType.success);
      }
    } on FirebaseAuthException catch (error) {
      if (mounted) setState(() => _error = _authErrorMessage(error));
    } on GoogleSignInException catch (error) {
      if (error.code != GoogleSignInExceptionCode.canceled && mounted) {
        setState(() => _error = error.toString());
      }
    } catch (error) {
      if (mounted) setState(() => _error = error.toString());
    } finally {
      if (mounted) setState(() => _busy = false);
    }
  }

  Future<void> _linkEmailPassword() async {
    final email = widget.user.email;
    final password = _newPasswordController.text;
    if (email == null || email.isEmpty) {
      setState(() => _error = 'This account does not have an email address to link.');
      return;
    }
    if (password.length < 6) {
      setState(() => _error = 'Password must be at least 6 characters.');
      return;
    }
    if (password != _confirmNewPasswordController.text) {
      setState(() => _error = 'Passwords do not match.');
      return;
    }

    setState(() {
      _busy = true;
      _error = null;
    });
    try {
      final credential = EmailAuthProvider.credential(email: email, password: password);
      await widget.user.linkWithCredential(credential);
      if (mounted) {
        setState(() => _linkedProviders.add(EmailAuthProvider.PROVIDER_ID));
        _newPasswordController.clear();
        _confirmNewPasswordController.clear();
        showSnackBar(context, 'Email/password sign-in linked.', type: SnackBarType.success);
      }
    } on FirebaseAuthException catch (error) {
      if (mounted) setState(() => _error = _authErrorMessage(error));
    } catch (error) {
      if (mounted) setState(() => _error = error.toString());
    } finally {
      if (mounted) setState(() => _busy = false);
    }
  }

  Future<void> _signOut() async {
    final auth = ref.read(knightForgeFirebaseAuthProvider);
    if (auth == null) return;
    setState(() {
      _busy = true;
      _error = null;
    });
    try {
      await auth.signOut();
      if (_googleSignInInitialization != null) await GoogleSignIn.instance.signOut();
    } catch (error) {
      if (mounted) setState(() => _error = error.toString());
    } finally {
      if (mounted) setState(() => _busy = false);
    }
  }

  @override
  Widget build(BuildContext context) {
    final profile = ref.watch(knightForgeProfileProvider(widget.user));
    final colors = ColorScheme.of(context);
    final hasGoogleProvider = _linkedProviders.contains(GoogleAuthProvider.PROVIDER_ID);
    final hasPasswordProvider = _linkedProviders.contains(EmailAuthProvider.PROVIDER_ID);
    return ListView(
      padding: const EdgeInsets.all(20),
      children: [
        Card(
          child: ListTile(
            leading: const Icon(Icons.verified_user_outlined),
            title: Text(widget.user.email ?? 'Knight Forge user'),
            subtitle: const Text('Signed in to the Knight Forge API'),
          ),
        ),
        const SizedBox(height: 12),
        if (!hasGoogleProvider)
          OutlinedButton.icon(
            onPressed: _busy ? null : _linkGoogle,
            icon: _busy
                ? const SizedBox.square(
                    dimension: 18,
                    child: CircularProgressIndicator.adaptive(strokeWidth: 2),
                  )
                : const Icon(Icons.link),
            label: const Text('Link Google sign-in'),
          ),
        if (!hasPasswordProvider && widget.user.email != null)
          Card(
            child: Padding(
              padding: const EdgeInsets.all(16),
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.stretch,
                children: [
                  Text(
                    'Add email/password sign-in',
                    style: Theme.of(context).textTheme.titleMedium,
                  ),
                  const SizedBox(height: 8),
                  Text('Use the same email address: ${widget.user.email}'),
                  TextField(
                    controller: _newPasswordController,
                    obscureText: true,
                    autofillHints: const [AutofillHints.newPassword],
                    decoration: const InputDecoration(labelText: 'New password'),
                  ),
                  TextField(
                    controller: _confirmNewPasswordController,
                    obscureText: true,
                    decoration: const InputDecoration(labelText: 'Confirm new password'),
                  ),
                  const SizedBox(height: 8),
                  FilledButton.tonalIcon(
                    onPressed: _busy ? null : _linkEmailPassword,
                    icon: _busy
                        ? const SizedBox.square(
                            dimension: 18,
                            child: CircularProgressIndicator.adaptive(strokeWidth: 2),
                          )
                        : const Icon(Icons.lock_outline),
                    label: const Text('Add email/password login'),
                  ),
                ],
              ),
            ),
          ),
        switch (profile) {
          AsyncData(:final value) => KnightForgeProfileEditor(profile: value, user: widget.user),
          AsyncError(:final error) => Card(
            child: Padding(
              padding: const EdgeInsets.all(16),
              child: Text(
                'The account is signed in, but its Firestore profile could not be loaded. '
                'Check that Firestore is enabled and the repository firestore.rules are '
                'deployed.\n\n$error',
                style: TextStyle(color: colors.error),
              ),
            ),
          ),
          _ => const Padding(
            padding: EdgeInsets.all(24),
            child: Center(child: CircularProgressIndicator.adaptive()),
          ),
        },
        if (_error != null) ...[
          const SizedBox(height: 12),
          Text(_error!, style: TextStyle(color: colors.error)),
        ],
        const SizedBox(height: 20),
        OutlinedButton.icon(
          onPressed: _busy ? null : _signOut,
          icon: _busy
              ? const SizedBox.square(
                  dimension: 18,
                  child: CircularProgressIndicator.adaptive(strokeWidth: 2),
                )
              : const Icon(Icons.logout),
          label: const Text('Sign out of Knight Forge'),
        ),
      ],
    );
  }
}

class const KnightForgeProfileEditor({required this.profile, required this.user, super.key})
    extends ConsumerStatefulWidget {
  final KnightForgeProfile profile;
  final User user;

  @override
  ConsumerState<KnightForgeProfileEditor> createState() => _KnightForgeProfileEditorState();
}

class _KnightForgeProfileEditorState extends ConsumerState<KnightForgeProfileEditor> {
  late final TextEditingController _displayNameController = TextEditingController(
    text: widget.profile.displayName,
  );
  bool _saving = false;
  String? _error;

  @override
  void didUpdateWidget(covariant KnightForgeProfileEditor oldWidget) {
    super.didUpdateWidget(oldWidget);
    if (oldWidget.profile.displayName != widget.profile.displayName) {
      _displayNameController.text = widget.profile.displayName;
    }
  }

  @override
  void dispose() {
    _displayNameController.dispose();
    super.dispose();
  }

  Future<void> _save() async {
    final name = _displayNameController.text.trim();
    if (name.isEmpty || name.length > 40) {
      setState(() => _error = 'Use a display name from 1 to 40 characters.');
      return;
    }

    setState(() {
      _saving = true;
      _error = null;
    });
    try {
      final repository = ref.read(knightForgeAccountRepositoryProvider);
      if (repository == null) throw StateError('Firestore is unavailable in this build.');
      await repository.updateDisplayName(widget.user.uid, name);
      ref.invalidate(knightForgeProfileProvider(widget.user));
      if (mounted)
        showSnackBar(context, 'Knight Forge profile updated.', type: SnackBarType.success);
    } catch (error) {
      if (mounted) setState(() => _error = error.toString());
    } finally {
      if (mounted) setState(() => _saving = false);
    }
  }

  @override
  Widget build(BuildContext context) {
    final colors = ColorScheme.of(context);
    return Card(
      child: Padding(
        padding: const EdgeInsets.all(16),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: [
            Text('Firestore profile', style: Theme.of(context).textTheme.titleMedium),
            const SizedBox(height: 12),
            TextField(
              controller: _displayNameController,
              maxLength: 40,
              textCapitalization: TextCapitalization.words,
              decoration: const InputDecoration(
                labelText: 'Display name',
                prefixIcon: Icon(Icons.badge_outlined),
              ),
            ),
            if (_error != null) ...[
              Text(_error!, style: TextStyle(color: colors.error)),
              const SizedBox(height: 8),
            ],
            FilledButton.tonalIcon(
              onPressed: _saving ? null : _save,
              icon: _saving
                  ? const SizedBox.square(
                      dimension: 18,
                      child: CircularProgressIndicator.adaptive(strokeWidth: 2),
                    )
                  : const Icon(Icons.save_outlined),
              label: const Text('Save profile'),
            ),
          ],
        ),
      ),
    );
  }
}

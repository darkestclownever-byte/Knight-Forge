import 'package:dartchess/dartchess.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:lichess_mobile/src/model/knight_forge_account.dart';
import 'package:lichess_mobile/src/model/knight_forge_api.dart';
import 'package:lichess_mobile/src/tab_navigation.dart';
import 'package:lichess_mobile/src/utils/navigation.dart';
import 'package:lichess_mobile/src/view/more/knight_forge_account_screen.dart';
import 'package:lichess_mobile/src/widgets/board_thumbnail.dart';
import 'package:lichess_mobile/src/widgets/feedback.dart';
import 'package:lichess_mobile/src/widgets/platform.dart';
import 'package:material_ui/material_ui.dart';

final knightForgePuzzlesProvider = FutureProvider.autoDispose<List<Map<String, dynamic>>>((
  Ref ref,
) {
  return ref.watch(knightForgeApiClientProvider).puzzles(limit: 100);
}, name: 'KnightForgePuzzlesProvider');

final knightForgePuzzleProgressProvider = FutureProvider.autoDispose<Map<String, dynamic>>((
  Ref ref,
) {
  ref.watch(knightForgeAuthStateProvider);
  return ref.watch(knightForgeApiClientProvider).puzzleProgress();
}, name: 'KnightForgePuzzleProgressProvider');

final knightForgeDailyPuzzleProvider = FutureProvider.autoDispose<Map<String, dynamic>>((Ref ref) {
  return ref.watch(knightForgeApiClientProvider).dailyPuzzle();
}, name: 'KnightForgeDailyPuzzleProvider');

final knightForgePuzzleProvider = FutureProvider.autoDispose.family<Map<String, dynamic>, String>((
  Ref ref,
  String id,
) {
  return ref.watch(knightForgeApiClientProvider).puzzle(id);
}, name: 'KnightForgePuzzleProvider');

final knightForgeTournamentsProvider = FutureProvider.autoDispose
    .family<List<Map<String, dynamic>>, String?>((Ref ref, String? status) {
      return ref.watch(knightForgeApiClientProvider).tournaments(status: status);
    }, name: 'KnightForgeTournamentsProvider');

final knightForgeStudiesProvider = FutureProvider.autoDispose<List<Map<String, dynamic>>>((
  Ref ref,
) {
  ref.watch(knightForgeAuthStateProvider);
  return ref.watch(knightForgeApiClientProvider).studies();
}, name: 'KnightForgeStudiesProvider');

final knightForgeStudyProvider = FutureProvider.autoDispose.family<Map<String, dynamic>, String>((
  Ref ref,
  String id,
) {
  ref.watch(knightForgeAuthStateProvider);
  return ref.watch(knightForgeApiClientProvider).getStudy(id);
}, name: 'KnightForgeStudyProvider');

class const KnightForgePuzzlesScreen({super.key}) extends ConsumerWidget {
  static Route<dynamic> buildRoute() {
    return buildScreenRoute(screen: const KnightForgePuzzlesScreen());
  }

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final puzzles = ref.watch(knightForgePuzzlesProvider);
    final dailyPuzzle = ref.watch(knightForgeDailyPuzzleProvider);
    final auth = ref.watch(knightForgeAuthStateProvider);
    final signedIn = auth.value != null;
    final progress = signedIn ? ref.watch(knightForgePuzzleProgressProvider) : null;

    return PlatformScaffold(
      appBar: const PlatformAppBar(title: Text('Server puzzles')),
      body: RefreshIndicator(
        onRefresh: () async {
          await ref.refresh(knightForgePuzzlesProvider.future);
          await ref.refresh(knightForgeDailyPuzzleProvider.future);
        },
        child: ListView(
          physics: const AlwaysScrollableScrollPhysics(),
          children: [
            if (progress != null)
              Padding(
                padding: const EdgeInsets.fromLTRB(16, 12, 16, 0),
                child: switch (progress) {
                  AsyncData(:final value) => Card(
                    child: ListTile(
                      leading: const Icon(Icons.insights_outlined),
                      title: Text('${value['solvedPuzzles'] ?? 0} puzzles solved'),
                      subtitle: Text(
                        '${value['attempts'] ?? 0} attempts · '
                        '${value['correctAttempts'] ?? 0} correct lines',
                      ),
                    ),
                  ),
                  AsyncError(:final error) => ListTile(
                    leading: const Icon(Icons.lock_outline),
                    title: const Text('Sign in to see your progress'),
                    subtitle: Text(error.toString()),
                    onTap: () => Navigator.of(
                      context,
                    ).pushHidingTabBar(KnightForgeAccountScreen.buildRoute()),
                  ),
                  _ => const LinearProgressIndicator(),
                },
              ),
            switch (dailyPuzzle) {
              AsyncData(:final value) => ListTile(
                leading: const Icon(Icons.today_outlined),
                title: const Text('Daily server puzzle'),
                subtitle: Text(
                  'Rating ${value['rating'] ?? '—'} · ${_themesLabel(value['themes'])}',
                ),
                trailing: const Icon(Icons.chevron_right),
                onTap: () {
                  final id = value['id'];
                  if (id is String) {
                    Navigator.of(context).pushHidingTabBar(KnightForgePuzzleScreen.buildRoute(id));
                  }
                },
              ),
              AsyncError(error: KnightForgeApiException(statusCode: 404)) =>
                const SizedBox.shrink(),
              AsyncError(:final error) => ListTile(
                leading: const Icon(Icons.info_outline),
                title: const Text('Daily puzzle unavailable'),
                subtitle: Text(error.toString()),
              ),
              _ => const SizedBox.shrink(),
            },
            switch (puzzles) {
              AsyncData(:final value) =>
                value.isEmpty
                    ? const _EmptyPanel(
                        icon: Icons.extension_outlined,
                        title: 'No server puzzles yet',
                        message:
                            'Import a puzzle collection into the personal API database '
                            'to populate this list.',
                      )
                    : Column(
                        children: [
                          for (final puzzle in value)
                            ListTile(
                              leading: const Icon(Icons.extension_outlined),
                              title: Text(
                                'Puzzle ${puzzle['id'] ?? ''} · ${puzzle['rating'] ?? '?'}',
                              ),
                              subtitle: Text(_themesLabel(puzzle['themes'])),
                              trailing: const Icon(Icons.chevron_right),
                              onTap: () {
                                final id = puzzle['id'];
                                if (id is String) {
                                  Navigator.of(
                                    context,
                                  ).pushHidingTabBar(KnightForgePuzzleScreen.buildRoute(id));
                                }
                              },
                            ),
                        ],
                      ),
              AsyncError(:final error) => _RetryPanel(
                message: error.toString(),
                onRetry: () => ref.invalidate(knightForgePuzzlesProvider),
              ),
              _ => const Padding(
                padding: EdgeInsets.all(32),
                child: Center(child: CircularProgressIndicator.adaptive()),
              ),
            },
          ],
        ),
      ),
    );
  }
}

class const KnightForgePuzzleScreen({required this.puzzleId, super.key}) extends ConsumerWidget {
  final String puzzleId;

  static Route<dynamic> buildRoute(String puzzleId) {
    return buildScreenRoute(screen: KnightForgePuzzleScreen(puzzleId: puzzleId));
  }

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final puzzle = ref.watch(knightForgePuzzleProvider(puzzleId));
    return PlatformScaffold(
      appBar: const PlatformAppBar(title: Text('Puzzle details')),
      body: switch (puzzle) {
        AsyncError(:final error) => _RetryPanel(
          message: error.toString(),
          onRetry: () => ref.invalidate(knightForgePuzzleProvider(puzzleId)),
        ),
        AsyncData(:final value) => KnightForgePuzzleDetails(puzzleId: puzzleId, puzzle: value),
        _ => const Center(child: CircularProgressIndicator.adaptive()),
      },
    );
  }
}

class const KnightForgePuzzleDetails({
  required this.puzzleId,
  required this.puzzle,
  super.key,
}) extends ConsumerStatefulWidget {
  final String puzzleId;
  final Map<String, dynamic> puzzle;

  @override
  ConsumerState<KnightForgePuzzleDetails> createState() => _KnightForgePuzzleDetailsState();
}

class _KnightForgePuzzleDetailsState extends ConsumerState<KnightForgePuzzleDetails> {
  final _movesController = TextEditingController();
  bool _submitting = false;
  String? _result;
  String? _error;

  @override
  void dispose() {
    _movesController.dispose();
    super.dispose();
  }

  Future<void> _submitAttempt() async {
    final moves = _movesController.text
        .split(RegExp(r'[\s,;]+'))
        .map((move) => move.trim())
        .where((move) => move.isNotEmpty)
        .toList(growable: false);
    if (moves.isEmpty) {
      setState(() {
        _error = 'Enter at least one UCI move, for example e2e4.';
        _result = null;
      });
      return;
    }
    if (ref.read(knightForgeFirebaseAuthProvider)?.currentUser == null) {
      Navigator.of(context).pushHidingTabBar(KnightForgeAccountScreen.buildRoute());
      return;
    }

    setState(() {
      _submitting = true;
      _error = null;
      _result = null;
    });
    try {
      final result = await ref
          .read(knightForgeApiClientProvider)
          .submitPuzzleAttempt(widget.puzzleId, moves);
      if (mounted) {
        setState(() {
          _result = result['solved'] == true
              ? 'Solved. Nice work!'
              : result['correct'] == true
              ? 'That line is correct so far. Continue the solution.'
              : 'Not quite. Try another line.';
        });
        ref.invalidate(knightForgePuzzleProgressProvider);
      }
    } catch (error) {
      if (mounted) setState(() => _error = error.toString());
    } finally {
      if (mounted) setState(() => _submitting = false);
    }
  }

  @override
  Widget build(BuildContext context) {
    final themes = widget.puzzle['themes'];
    final themesText = themes is List<Object?> ? themes.whereType<String>().join(' · ') : 'No tags';
    final fen = widget.puzzle['fen'];
    final hasValidFen = fen is String && _isValidFen(fen);
    return ListView(
      padding: const EdgeInsets.all(16),
      children: [
        if (hasValidFen)
          LayoutBuilder(
            builder: (context, constraints) => Center(
              child: BoardThumbnail(
                size: constraints.maxWidth.clamp(0.0, 400.0).toDouble(),
                orientation: Side.white,
                fen: fen as String,
              ),
            ),
          ),
        Card(
          child: Padding(
            padding: const EdgeInsets.all(16),
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                Text(
                  'Rating ${widget.puzzle['rating'] ?? '—'}',
                  style: Theme.of(context).textTheme.titleLarge,
                ),
                const SizedBox(height: 8),
                Text('Themes: $themesText'),
                const SizedBox(height: 12),
                Text('FEN', style: Theme.of(context).textTheme.labelLarge),
                SelectableText('${widget.puzzle['fen'] ?? ''}'),
              ],
            ),
          ),
        ),
        const SizedBox(height: 16),
        const Text(
          'The server checks your moves without sending the solution to the app. '
          'Moves are UCI notation; separate them with spaces or commas.',
        ),
        const SizedBox(height: 12),
        TextField(
          controller: _movesController,
          minLines: 1,
          maxLines: 3,
          autocorrect: false,
          decoration: const InputDecoration(
            border: OutlineInputBorder(),
            labelText: 'Your move line',
            hintText: 'e2e4 e7e5',
          ),
        ),
        const SizedBox(height: 12),
        FilledButton.icon(
          onPressed: _submitting ? null : _submitAttempt,
          icon: _submitting
              ? const SizedBox.square(
                  dimension: 18,
                  child: CircularProgressIndicator.adaptive(strokeWidth: 2),
                )
              : const Icon(Icons.check_circle_outline),
          label: const Text('Check attempt'),
        ),
        if (_error != null) ...[
          const SizedBox(height: 12),
          Text(_error!, style: TextStyle(color: ColorScheme.of(context).error)),
        ],
        if (_result != null) ...[
          const SizedBox(height: 12),
          Text(_result!, style: Theme.of(context).textTheme.titleMedium),
        ],
      ],
    );
  }
}

class const KnightForgeTournamentsScreen({super.key}) extends ConsumerStatefulWidget {
  static Route<dynamic> buildRoute() {
    return buildScreenRoute(screen: const KnightForgeTournamentsScreen());
  }

  @override
  ConsumerState<KnightForgeTournamentsScreen> createState() => _KnightForgeTournamentsScreenState();
}

class _KnightForgeTournamentsScreenState extends ConsumerState<KnightForgeTournamentsScreen> {
  final Set<String> _joining = {};

  Future<void> _joinTournament(String id) async {
    if (ref.read(knightForgeFirebaseAuthProvider)?.currentUser == null) {
      await Navigator.of(context).pushHidingTabBar(KnightForgeAccountScreen.buildRoute());
      return;
    }
    setState(() => _joining.add(id));
    try {
      final result = await ref.read(knightForgeApiClientProvider).joinTournament(id);
      ref.invalidate(knightForgeTournamentsProvider('open'));
      final alreadyJoined = result['alreadyJoined'] == true;
      if (mounted) {
        showSnackBar(
          context,
          alreadyJoined ? 'You are already registered.' : 'Tournament registration confirmed.',
          type: SnackBarType.success,
        );
      }
    } catch (error) {
      if (mounted) showSnackBar(context, error.toString(), type: SnackBarType.error);
    } finally {
      if (mounted) setState(() => _joining.remove(id));
    }
  }

  Future<void> _createTournament() async {
    if (ref.read(knightForgeFirebaseAuthProvider)?.currentUser == null) {
      await Navigator.of(context).pushHidingTabBar(KnightForgeAccountScreen.buildRoute());
      return;
    }
    await Navigator.of(context).pushHidingTabBar(KnightForgeTournamentCreateScreen.buildRoute());
    ref.invalidate(knightForgeTournamentsProvider('open'));
  }

  @override
  Widget build(BuildContext context) {
    final tournaments = ref.watch(knightForgeTournamentsProvider('open'));
    return PlatformScaffold(
      appBar: PlatformAppBar(
        title: const Text('Tournaments'),
        actions: [
          IconButton(
            tooltip: 'Create tournament',
            onPressed: _createTournament,
            icon: const Icon(Icons.add),
          ),
        ],
      ),
      body: RefreshIndicator(
        onRefresh: () async => ref.refresh(knightForgeTournamentsProvider('open').future),
        child: ListView(
          physics: const AlwaysScrollableScrollPhysics(),
          children: [
            const Padding(
              padding: EdgeInsets.fromLTRB(16, 16, 16, 8),
              child: Text(
                'Registration only: pairings, rounds, standings and live games are not '
                'available on this API yet.',
              ),
            ),
            switch (tournaments) {
              AsyncData(:final value) =>
                value.isEmpty
                    ? const _EmptyPanel(
                        icon: Icons.emoji_events_outlined,
                        title: 'No open tournaments',
                        message: 'Create an event or refresh later to check for new registrations.',
                      )
                    : Column(
                        children: [
                          for (final event in value)
                            KnightForgeTournamentTile(
                              tournament: event,
                              joining: _joining.contains(event['id']),
                              onJoin: () {
                                final id = event['id'];
                                if (id is String) _joinTournament(id);
                              },
                            ),
                        ],
                      ),
              AsyncError(:final error) => _RetryPanel(
                message: error.toString(),
                onRetry: () => ref.invalidate(knightForgeTournamentsProvider('open')),
              ),
              _ => const Padding(
                padding: EdgeInsets.all(32),
                child: Center(child: CircularProgressIndicator.adaptive()),
              ),
            },
          ],
        ),
      ),
    );
  }
}

class const KnightForgeTournamentTile({
    required this.tournament,
    required this.joining,
    required this.onJoin,
    super.key,
  }) extends StatelessWidget {
  final Map<String, dynamic> tournament;
  final bool joining;
  final VoidCallback onJoin;

  @override
  Widget build(BuildContext context) {
    final startsAt = DateTime.tryParse('${tournament['startsAt'] ?? ''}')?.toLocal();
    final timeControl = tournament['timeControl'];
    final initialSeconds = timeControl is Map<String, dynamic>
        ? timeControl['initialSeconds']
        : null;
    final incrementSeconds = timeControl is Map<String, dynamic>
        ? timeControl['incrementSeconds']
        : null;
    final timeControlText = initialSeconds is int
        ? '${initialSeconds ~/ 60}+${incrementSeconds ?? 0}'
        : 'Time control not set';
    final players = tournament['playerCount'] ?? 0;
    final capacity = tournament['maxPlayers'] ?? '?';

    return Card(
      margin: const EdgeInsets.symmetric(horizontal: 12, vertical: 6),
      child: Column(
        children: [
          ListTile(
            leading: const Icon(Icons.emoji_events_outlined),
            title: Text('${tournament['title'] ?? 'Tournament'}'),
            subtitle: Text(
              '${startsAt == null ? 'Start time unknown' : startsAt.toString()}\n'
              '$timeControlText · $players / $capacity players',
            ),
            isThreeLine: true,
          ),
          Padding(
            padding: const EdgeInsets.fromLTRB(16, 0, 16, 12),
            child: SizedBox(
              width: double.infinity,
              child: OutlinedButton.icon(
                onPressed: joining ? null : onJoin,
                icon: joining
                    ? const SizedBox.square(
                        dimension: 18,
                        child: CircularProgressIndicator.adaptive(strokeWidth: 2),
                      )
                    : const Icon(Icons.how_to_reg_outlined),
                label: const Text('Register'),
              ),
            ),
          ),
        ],
      ),
    );
  }
}

class const KnightForgeTournamentCreateScreen({super.key}) extends ConsumerStatefulWidget {
  static Route<dynamic> buildRoute() {
    return buildScreenRoute(screen: const KnightForgeTournamentCreateScreen());
  }

  @override
  ConsumerState<KnightForgeTournamentCreateScreen> createState() =>
      _KnightForgeTournamentCreateScreenState();
}

class _KnightForgeTournamentCreateScreenState
    extends ConsumerState<KnightForgeTournamentCreateScreen> {
  final _formKey = GlobalKey<FormState>();
  final _titleController = TextEditingController();
  final _descriptionController = TextEditingController();
  final _playersController = TextEditingController(text: '16');
  final _minutesController = TextEditingController(text: '5');
  final _incrementController = TextEditingController(text: '3');
  DateTime _startsAt = DateTime.now().add(const Duration(hours: 1));
  bool _saving = false;
  String? _error;

  @override
  void dispose() {
    _titleController.dispose();
    _descriptionController.dispose();
    _playersController.dispose();
    _minutesController.dispose();
    _incrementController.dispose();
    super.dispose();
  }

  Future<void> _chooseStart() async {
    final date = await showDatePicker(
      context: context,
      initialDate: _startsAt,
      firstDate: DateTime.now(),
      lastDate: DateTime.now().add(const Duration(days: 365)),
    );
    if (date == null || !mounted) return;
    final time = await showTimePicker(
      context: context,
      initialTime: TimeOfDay.fromDateTime(_startsAt),
    );
    if (time == null || !mounted) return;
    setState(() {
      _startsAt = DateTime(date.year, date.month, date.day, time.hour, time.minute);
    });
  }

  Future<void> _save() async {
    if (!(_formKey.currentState?.validate() ?? false)) return;
    setState(() {
      _saving = true;
      _error = null;
    });
    try {
      await ref
          .read(knightForgeApiClientProvider)
          .createTournament(
            title: _titleController.text.trim(),
            description: _descriptionController.text.trim(),
            startsAt: _startsAt,
            initialSeconds: int.parse(_minutesController.text) * 60,
            incrementSeconds: int.parse(_incrementController.text),
            maxPlayers: int.parse(_playersController.text),
          );
      if (mounted) Navigator.of(context).pop();
    } catch (error) {
      if (mounted) setState(() => _error = error.toString());
    } finally {
      if (mounted) setState(() => _saving = false);
    }
  }

  String? _integerValidator(String? value, {required int minimum, required int maximum}) {
    final number = int.tryParse(value ?? '');
    if (number == null || number < minimum || number > maximum) {
      return 'Enter a whole number from $minimum to $maximum.';
    }
    return null;
  }

  @override
  Widget build(BuildContext context) {
    return PlatformScaffold(
      appBar: const PlatformAppBar(title: Text('Create tournament')),
      body: ListView(
        padding: const EdgeInsets.all(16),
        children: [
          const Text(
            'Create an event and let players register. Pairings and games are not included yet.',
          ),
          const SizedBox(height: 16),
          Form(
            key: _formKey,
            child: Column(
              children: [
                TextFormField(
                  controller: _titleController,
                  maxLength: 80,
                  textCapitalization: TextCapitalization.sentences,
                  decoration: const InputDecoration(labelText: 'Title'),
                  validator: (value) => (value?.trim().isEmpty ?? true) ? 'Enter a title.' : null,
                ),
                TextFormField(
                  controller: _descriptionController,
                  maxLength: 500,
                  maxLines: 3,
                  decoration: const InputDecoration(labelText: 'Description (optional)'),
                ),
                const SizedBox(height: 8),
                OutlinedButton.icon(
                  onPressed: _chooseStart,
                  icon: const Icon(Icons.schedule),
                  label: Text('Starts ${_startsAt.toLocal()}'),
                ),
                TextFormField(
                  controller: _playersController,
                  keyboardType: TextInputType.number,
                  decoration: const InputDecoration(labelText: 'Maximum players (2–512)'),
                  validator: (value) => _integerValidator(value, minimum: 2, maximum: 512),
                ),
                Row(
                  children: [
                    Expanded(
                      child: TextFormField(
                        controller: _minutesController,
                        keyboardType: TextInputType.number,
                        decoration: const InputDecoration(labelText: 'Minutes'),
                        validator: (value) => _integerValidator(value, minimum: 1, maximum: 1440),
                      ),
                    ),
                    const SizedBox(width: 12),
                    Expanded(
                      child: TextFormField(
                        controller: _incrementController,
                        keyboardType: TextInputType.number,
                        decoration: const InputDecoration(labelText: 'Increment (sec)'),
                        validator: (value) => _integerValidator(value, minimum: 0, maximum: 60),
                      ),
                    ),
                  ],
                ),
              ],
            ),
          ),
          if (_error != null) ...[
            const SizedBox(height: 12),
            Text(_error!, style: TextStyle(color: ColorScheme.of(context).error)),
          ],
          const SizedBox(height: 16),
          FilledButton.icon(
            onPressed: _saving ? null : _save,
            icon: _saving
                ? const SizedBox.square(
                    dimension: 18,
                    child: CircularProgressIndicator.adaptive(strokeWidth: 2),
                  )
                : const Icon(Icons.add_circle_outline),
            label: const Text('Create event'),
          ),
        ],
      ),
    );
  }
}

class const KnightForgeStudiesScreen({super.key}) extends ConsumerWidget {
  static Route<dynamic> buildRoute() {
    return buildScreenRoute(screen: const KnightForgeStudiesScreen());
  }

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final studies = ref.watch(knightForgeStudiesProvider);
    return PlatformScaffold(
      appBar: PlatformAppBar(
        title: const Text('PGN studies'),
        actions: [
          IconButton(
            tooltip: 'Create study',
            onPressed: () async {
              if (ref.read(knightForgeFirebaseAuthProvider)?.currentUser == null) {
                await Navigator.of(context).pushHidingTabBar(KnightForgeAccountScreen.buildRoute());
                return;
              }
              await Navigator.of(
                context,
              ).pushHidingTabBar(KnightForgeStudyCreateScreen.buildRoute());
              ref.invalidate(knightForgeStudiesProvider);
            },
            icon: const Icon(Icons.add),
          ),
        ],
      ),
      body: RefreshIndicator(
        onRefresh: () async => ref.refresh(knightForgeStudiesProvider.future),
        child: ListView(
          physics: const AlwaysScrollableScrollPhysics(),
          children: [
            const Padding(
              padding: EdgeInsets.fromLTRB(16, 16, 16, 8),
              child: Text(
                'These are PGN documents, not live collaborative studies. Private studies '
                'are visible only to their owner.',
              ),
            ),
            switch (studies) {
              AsyncData(:final value) =>
                value.isEmpty
                    ? const _EmptyPanel(
                        icon: Icons.menu_book_outlined,
                        title: 'No visible studies',
                        message: 'Create a private study or publish a PGN for others to read.',
                      )
                    : Column(
                        children: [
                          for (final study in value)
                            ListTile(
                              leading: const Icon(Icons.menu_book_outlined),
                              title: Text('${study['title'] ?? 'PGN study'}'),
                              subtitle: Text(
                                '${study['visibility'] ?? 'public'} · '
                                'revision ${study['revision'] ?? '?'}',
                              ),
                              trailing: const Icon(Icons.chevron_right),
                              onTap: () {
                                final id = study['id'];
                                if (id is String) {
                                  Navigator.of(
                                    context,
                                  ).pushHidingTabBar(KnightForgeStudyScreen.buildRoute(id));
                                }
                              },
                            ),
                        ],
                      ),
              AsyncError(:final error) => _RetryPanel(
                message: error.toString(),
                onRetry: () => ref.invalidate(knightForgeStudiesProvider),
              ),
              _ => const Padding(
                padding: EdgeInsets.all(32),
                child: Center(child: CircularProgressIndicator.adaptive()),
              ),
            },
          ],
        ),
      ),
    );
  }
}

class const KnightForgeStudyCreateScreen({super.key}) extends ConsumerStatefulWidget {
  static Route<dynamic> buildRoute() {
    return buildScreenRoute(screen: const KnightForgeStudyCreateScreen());
  }

  @override
  ConsumerState<KnightForgeStudyCreateScreen> createState() => _KnightForgeStudyCreateScreenState();
}

class _KnightForgeStudyCreateScreenState extends ConsumerState<KnightForgeStudyCreateScreen> {
  final _formKey = GlobalKey<FormState>();
  final _titleController = TextEditingController();
  final _pgnController = TextEditingController(text: '*');
  String _visibility = 'private';
  bool _saving = false;
  String? _error;

  @override
  void dispose() {
    _titleController.dispose();
    _pgnController.dispose();
    super.dispose();
  }

  Future<void> _save() async {
    if (!(_formKey.currentState?.validate() ?? false)) return;
    setState(() {
      _saving = true;
      _error = null;
    });
    try {
      await ref
          .read(knightForgeApiClientProvider)
          .createStudy(
            title: _titleController.text.trim(),
            pgn: _pgnController.text,
            visibility: _visibility,
          );
      if (mounted) Navigator.of(context).pop();
    } catch (error) {
      if (mounted) setState(() => _error = error.toString());
    } finally {
      if (mounted) setState(() => _saving = false);
    }
  }

  @override
  Widget build(BuildContext context) {
    return PlatformScaffold(
      appBar: const PlatformAppBar(title: Text('Create PGN study')),
      body: ListView(
        padding: const EdgeInsets.all(16),
        children: [
          Form(
            key: _formKey,
            child: Column(
              children: [
                TextFormField(
                  controller: _titleController,
                  maxLength: 100,
                  decoration: const InputDecoration(labelText: 'Title'),
                  validator: (value) => (value?.trim().isEmpty ?? true) ? 'Enter a title.' : null,
                ),
                DropdownButtonFormField<String>(
                  initialValue: _visibility,
                  decoration: const InputDecoration(labelText: 'Visibility'),
                  items: const [
                    DropdownMenuItem(value: 'private', child: Text('Private')),
                    DropdownMenuItem(value: 'public', child: Text('Public')),
                  ],
                  onChanged: (value) {
                    if (value != null) setState(() => _visibility = value);
                  },
                ),
                TextFormField(
                  controller: _pgnController,
                  minLines: 8,
                  maxLines: 16,
                  autocorrect: false,
                  decoration: const InputDecoration(
                    labelText: 'PGN',
                    alignLabelWithHint: true,
                    border: OutlineInputBorder(),
                  ),
                  validator: (value) => (value?.isEmpty ?? true) ? 'Add PGN text.' : null,
                ),
              ],
            ),
          ),
          if (_error != null) ...[
            const SizedBox(height: 12),
            Text(_error!, style: TextStyle(color: ColorScheme.of(context).error)),
          ],
          const SizedBox(height: 16),
          FilledButton.icon(
            onPressed: _saving ? null : _save,
            icon: _saving
                ? const SizedBox.square(
                    dimension: 18,
                    child: CircularProgressIndicator.adaptive(strokeWidth: 2),
                  )
                : const Icon(Icons.save_outlined),
            label: const Text('Save study'),
          ),
        ],
      ),
    );
  }
}

class const KnightForgeStudyScreen({required this.studyId, super.key}) extends ConsumerWidget {
  final String studyId;

  static Route<dynamic> buildRoute(String studyId) {
    return buildScreenRoute(screen: KnightForgeStudyScreen(studyId: studyId));
  }

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final study = ref.watch(knightForgeStudyProvider(studyId));
    final uid = ref.watch(knightForgeAuthStateProvider).value?.uid;
    return PlatformScaffold(
      appBar: const PlatformAppBar(title: Text('PGN study')),
      body: switch (study) {
        AsyncData(:final value) => KnightForgeStudyEditor(study: value, uid: uid),
        AsyncError(:final error) => _RetryPanel(
          message: error.toString(),
          onRetry: () => ref.invalidate(knightForgeStudyProvider(studyId)),
        ),
        _ => const Center(child: CircularProgressIndicator.adaptive()),
      },
    );
  }
}

class const KnightForgeStudyEditor({required this.study, required this.uid, super.key})
    extends ConsumerStatefulWidget {
  final Map<String, dynamic> study;
  final String? uid;

  @override
  ConsumerState<KnightForgeStudyEditor> createState() => _KnightForgeStudyEditorState();
}

class _KnightForgeStudyEditorState extends ConsumerState<KnightForgeStudyEditor> {
  late final TextEditingController _titleController = TextEditingController(
    text: '${widget.study['title'] ?? ''}',
  );
  late final TextEditingController _pgnController = TextEditingController(
    text: '${widget.study['pgn'] ?? ''}',
  );
  String _visibility = 'private';
  String? _error;
  bool _saving = false;
  bool _deleting = false;

  @override
  void initState() {
    super.initState();
    _visibility = '${widget.study['visibility'] ?? 'private'}';
  }

  @override
  void didUpdateWidget(covariant KnightForgeStudyEditor oldWidget) {
    super.didUpdateWidget(oldWidget);
    if (oldWidget.study['revision'] != widget.study['revision']) {
      _titleController.text = '${widget.study['title'] ?? ''}';
      _pgnController.text = '${widget.study['pgn'] ?? ''}';
      _visibility = '${widget.study['visibility'] ?? 'private'}';
    }
  }

  @override
  void dispose() {
    _titleController.dispose();
    _pgnController.dispose();
    super.dispose();
  }

  Future<void> _save() async {
    final revision = widget.study['revision'];
    if (revision is! int) return;
    setState(() {
      _saving = true;
      _error = null;
    });
    try {
      await ref
          .read(knightForgeApiClientProvider)
          .updateStudy(
            id: '${widget.study['id']}',
            revision: revision,
            title: _titleController.text.trim(),
            pgn: _pgnController.text,
            visibility: _visibility,
          );
      ref.invalidate(knightForgeStudyProvider('${widget.study['id']}'));
      ref.invalidate(knightForgeStudiesProvider);
    } catch (error) {
      if (error case KnightForgeApiException(:final statusCode) when statusCode == 409) {
        ref.invalidate(knightForgeStudyProvider('${widget.study['id']}'));
      }
      if (mounted) setState(() => _error = error.toString());
    } finally {
      if (mounted) setState(() => _saving = false);
    }
  }

  Future<void> _delete() async {
    final confirmed = await showDialog<bool>(
      context: context,
      builder: (context) => AlertDialog(
        title: const Text('Delete study?'),
        content: const Text('This permanently removes the PGN document from the personal server.'),
        actions: [
          TextButton(onPressed: () => Navigator.pop(context, false), child: const Text('Cancel')),
          FilledButton(onPressed: () => Navigator.pop(context, true), child: const Text('Delete')),
        ],
      ),
    );
    if (confirmed != true || !mounted) return;
    setState(() {
      _deleting = true;
      _error = null;
    });
    try {
      await ref.read(knightForgeApiClientProvider).deleteStudy('${widget.study['id']}');
      ref.invalidate(knightForgeStudiesProvider);
      if (mounted) Navigator.of(context).pop();
    } catch (error) {
      if (mounted) setState(() => _error = error.toString());
    } finally {
      if (mounted) setState(() => _deleting = false);
    }
  }

  @override
  Widget build(BuildContext context) {
    final isOwner = widget.uid != null && widget.study['ownerUid'] == widget.uid;
    final visibility = '${widget.study['visibility'] ?? 'public'}';
    return ListView(
      padding: const EdgeInsets.all(16),
      children: [
        if (isOwner)
          DropdownButtonFormField<String>(
            initialValue: _visibility,
            decoration: const InputDecoration(labelText: 'Visibility'),
            items: const [
              DropdownMenuItem(value: 'private', child: Text('Private')),
              DropdownMenuItem(value: 'public', child: Text('Public')),
              DropdownMenuItem(value: 'unlisted', child: Text('Unlisted')),
            ],
            onChanged: (value) {
              if (value != null) setState(() => _visibility = value);
            },
          )
        else
          Text(visibility, style: Theme.of(context).textTheme.labelLarge),
        const SizedBox(height: 12),
        TextField(
          controller: _titleController,
          readOnly: !isOwner,
          maxLength: 100,
          decoration: const InputDecoration(labelText: 'Title'),
        ),
        TextField(
          controller: _pgnController,
          readOnly: !isOwner,
          minLines: 10,
          maxLines: 20,
          autocorrect: false,
          decoration: const InputDecoration(
            labelText: 'PGN',
            alignLabelWithHint: true,
            border: OutlineInputBorder(),
          ),
        ),
        const SizedBox(height: 8),
        Text('Revision ${widget.study['revision'] ?? '?'}'),
        if (isOwner) ...[
          const SizedBox(height: 12),
          FilledButton.icon(
            onPressed: _saving ? null : _save,
            icon: _saving
                ? const SizedBox.square(
                    dimension: 18,
                    child: CircularProgressIndicator.adaptive(strokeWidth: 2),
                  )
                : const Icon(Icons.save_outlined),
            label: const Text('Save changes'),
          ),
          OutlinedButton.icon(
            onPressed: _deleting ? null : _delete,
            icon: _deleting
                ? const SizedBox.square(
                    dimension: 18,
                    child: CircularProgressIndicator.adaptive(strokeWidth: 2),
                  )
                : const Icon(Icons.delete_outline),
            label: const Text('Delete study'),
          ),
        ],
        if (_error != null) ...[
          const SizedBox(height: 12),
          Text(_error!, style: TextStyle(color: ColorScheme.of(context).error)),
        ],
      ],
    );
  }
}

class const _EmptyPanel({required this.icon, required this.title, required this.message})
    extends StatelessWidget {
  final IconData icon;
  final String title;
  final String message;

  @override
  Widget build(BuildContext context) {
    return Padding(
      padding: const EdgeInsets.all(32),
      child: Column(
        mainAxisSize: MainAxisSize.min,
        children: [
          Icon(icon, size: 42, color: ColorScheme.of(context).primary),
          const SizedBox(height: 12),
          Text(title, style: Theme.of(context).textTheme.titleMedium, textAlign: TextAlign.center),
          const SizedBox(height: 8),
          Text(message, textAlign: TextAlign.center),
        ],
      ),
    );
  }
}

class const _RetryPanel({required this.message, required this.onRetry}) extends StatelessWidget {
  final String message;
  final VoidCallback onRetry;

  @override
  Widget build(BuildContext context) {
    return Padding(
      padding: const EdgeInsets.all(24),
      child: Column(
        mainAxisSize: MainAxisSize.min,
        children: [
          const Icon(Icons.cloud_off_outlined, size: 40),
          const SizedBox(height: 12),
          Text(message, textAlign: TextAlign.center),
          const SizedBox(height: 12),
          OutlinedButton.icon(
            onPressed: onRetry,
            icon: const Icon(Icons.refresh),
            label: const Text('Retry'),
          ),
        ],
      ),
    );
  }
}

String _themesLabel(Object? themes) {
  if (themes is List<Object?>) {
    final names = themes.whereType<String>().toList(growable: false);
    if (names.isNotEmpty) return names.join(' · ');
  }
  return 'No themes';
}

bool _isValidFen(String fen) {
  try {
    Chess.fromSetup(Setup.parseFen(fen));
    return true;
  } on FormatException {
    return false;
  } on ArgumentError {
    return false;
  }
}

import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:lichess_mobile/src/model/knight_forge_account.dart';
import 'package:lichess_mobile/src/model/knight_forge_api.dart';
import 'package:lichess_mobile/src/tab_navigation.dart';
import 'package:lichess_mobile/src/utils/navigation.dart';
import 'package:lichess_mobile/src/view/more/knight_forge_account_screen.dart';
import 'package:lichess_mobile/src/view/more/knight_forge_api_features.dart';
import 'package:lichess_mobile/src/widgets/platform.dart';
import 'package:material_ui/material_ui.dart';

class const KnightForgeApiScreen({super.key}) extends ConsumerWidget {
  static Route<dynamic> buildRoute() {
    return buildScreenRoute(screen: const KnightForgeApiScreen());
  }

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final overview = ref.watch(knightForgeApiOverviewProvider);
    final apiBaseUri = ref.watch(knightForgeApiBaseUriProvider);
    final account = ref.watch(knightForgeAuthStateProvider);
    final accountLabel = switch (account) {
      AsyncData(:final value) =>
        value == null
            ? 'Sign in for protected features'
            : 'Signed in as ${value.email ?? value.uid}',
      AsyncError() => 'Account status unavailable',
      _ => 'Checking account…',
    };

    return PlatformScaffold(
      appBar: const PlatformAppBar(title: Text('Knight Forge server')),
      body: RefreshIndicator(
        onRefresh: () async => ref.refresh(knightForgeApiOverviewProvider.future),
        child: ListView(
          physics: const AlwaysScrollableScrollPhysics(),
          padding: const EdgeInsets.all(16),
          children: [
            const Text('Your Android app connects to the personal HTTPS API.'),
            const SizedBox(height: 4),
            Text('API origin: $apiBaseUri'),
            const SizedBox(height: 12),
            Card(
              child: ListTile(
                leading: const Icon(Icons.account_circle_outlined),
                title: const Text('Knight Forge account'),
                subtitle: Text(accountLabel),
                trailing: const Icon(Icons.chevron_right),
                onTap: () =>
                    Navigator.of(context).pushHidingTabBar(KnightForgeAccountScreen.buildRoute()),
              ),
            ),
            const SizedBox(height: 8),
            Card(
              child: Column(
                children: [
                  ListTile(
                    leading: const Icon(Icons.extension_outlined),
                    title: const Text('Server puzzles'),
                    subtitle: const Text('Browse the imported set and submit attempts'),
                    trailing: const Icon(Icons.chevron_right),
                    onTap: () =>
                        Navigator.of(context)
                            .pushHidingTabBar(KnightForgePuzzlesScreen.buildRoute()),
                  ),
                  const Divider(height: 1, indent: 56),
                  ListTile(
                    leading: const Icon(Icons.emoji_events_outlined),
                    title: const Text('Tournaments'),
                    subtitle: const Text('Create events and register players'),
                    trailing: const Icon(Icons.chevron_right),
                    onTap: () =>
                        Navigator.of(context)
                            .pushHidingTabBar(KnightForgeTournamentsScreen.buildRoute()),
                  ),
                  const Divider(height: 1, indent: 56),
                  ListTile(
                    leading: const Icon(Icons.menu_book_outlined),
                    title: const Text('PGN studies'),
                    subtitle: const Text('Create and share PGN documents'),
                    trailing: const Icon(Icons.chevron_right),
                    onTap: () =>
                        Navigator.of(context)
                            .pushHidingTabBar(KnightForgeStudiesScreen.buildRoute()),
                  ),
                ],
              ),
            ),
            const SizedBox(height: 16),
            switch (overview) {
              AsyncData(:final value) => Column(
                children: [
                  Card(
                    child: ListTile(
                      leading: Icon(
                        value.health.isHealthy
                            ? Icons.cloud_done_outlined
                            : Icons.cloud_off_outlined,
                        color: value.health.isHealthy
                            ? ColorScheme.of(context).primary
                            : ColorScheme.of(context).error,
                      ),
                      title: Text(value.health.isHealthy ? 'API online' : 'API needs attention'),
                      subtitle: Text('Database: ${value.health.database} · $apiBaseUri'),
                    ),
                  ),
                  Card(
                    child: Column(
                      children: [
                        ListTile(
                          leading: const Icon(Icons.extension_outlined),
                          title: const Text('Puzzles available'),
                          trailing: Text('${value.puzzleCount}'),
                          onTap: () =>
                              Navigator.of(context)
                                  .pushHidingTabBar(KnightForgePuzzlesScreen.buildRoute()),
                        ),
                        ListTile(
                          leading: const Icon(Icons.emoji_events_outlined),
                          title: const Text('Open tournaments'),
                          trailing: Text('${value.openTournamentCount}'),
                          onTap: () =>
                              Navigator.of(context)
                                  .pushHidingTabBar(KnightForgeTournamentsScreen.buildRoute()),
                        ),
                        ListTile(
                          leading: const Icon(Icons.menu_book_outlined),
                          title: const Text('Visible PGN studies'),
                          trailing: Text('${value.visibleStudyCount}'),
                          onTap: () =>
                              Navigator.of(context)
                                  .pushHidingTabBar(KnightForgeStudiesScreen.buildRoute()),
                        ),
                      ],
                    ),
                  ),
                ],
              ),
              AsyncError(:final error) => Card(
                child: ListTile(
                  leading: const Icon(Icons.error_outline),
                  title: const Text('Could not reach the API'),
                  subtitle: Text(error.toString()),
                  trailing: IconButton(
                    tooltip: 'Retry',
                    onPressed: () => ref.invalidate(knightForgeApiOverviewProvider),
                    icon: const Icon(Icons.refresh),
                  ),
                ),
              ),
              _ => const Center(child: CircularProgressIndicator.adaptive()),
            },
            const SizedBox(height: 12),
            const Text(
              'Tournament pairings/live games and collaborative study editing are not '
              'provided by this API yet.',
              textAlign: TextAlign.center,
            ),
          ],
        ),
      ),
    );
  }
}

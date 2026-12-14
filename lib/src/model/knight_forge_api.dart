import 'dart:convert';

import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:http/http.dart' as http;
import 'package:lichess_mobile/src/model/knight_forge_account.dart';

const _defaultApiBaseUrl = String.fromEnvironment(
  'KNIGHTFORGE_API_BASE_URL',
  defaultValue: 'https://api.kptyagi.store',
);

typedef KnightForgeIdTokenProvider = Future<String?> Function();

/// An HTTP error returned by the Knight Forge personal API.
class KnightForgeApiException implements Exception {
  const KnightForgeApiException(this.statusCode, this.message);

  final int statusCode;
  final String message;

  @override
  String toString() => 'Knight Forge API ($statusCode): $message';
}

class KnightForgeApiHealth {
  const KnightForgeApiHealth({required this.status, required this.database});

  final String status;
  final String database;

  bool get isHealthy => status == 'ok' && database == 'ok';

  factory KnightForgeApiHealth.fromJson(Map<String, dynamic> json) {
    return KnightForgeApiHealth(
      status: _requiredString(json, 'status'),
      database: _requiredString(json, 'database'),
    );
  }
}

class KnightForgeApiOverview {
  const KnightForgeApiOverview({
    required this.health,
    required this.puzzleCount,
    required this.openTournamentCount,
    required this.visibleStudyCount,
  });

  final KnightForgeApiHealth health;
  final int puzzleCount;
  final int openTournamentCount;
  final int visibleStudyCount;
}

/// Client for the Android app's personal Knight Forge API.
///
/// A Firebase ID-token callback can be injected for protected calls. Public reads work without one.
class KnightForgeApiClient {
  KnightForgeApiClient({
    required http.Client httpClient,
    Uri? baseUri,
    KnightForgeIdTokenProvider? idTokenProvider,
    this.timeout = const Duration(seconds: 15),
  }) : _httpClient = httpClient,
       _baseUri = baseUri ?? Uri.parse(_defaultApiBaseUrl),
       _idTokenProvider = idTokenProvider {
    if (!_baseUri.hasScheme || !_baseUri.hasAuthority) {
      throw ArgumentError.value(_baseUri, 'baseUri', 'Must be an absolute HTTP(S) URL.');
    }
    if (_baseUri.scheme != 'https' &&
        _baseUri.host != 'localhost' &&
        _baseUri.host != '127.0.0.1') {
      throw ArgumentError.value(_baseUri, 'baseUri', 'Production API URLs must use HTTPS.');
    }
    if (_baseUri.path.isNotEmpty && _baseUri.path != '/') {
      throw ArgumentError.value(_baseUri, 'baseUri', 'Use the API origin only, without a path.');
    }
  }

  final http.Client _httpClient;
  final Uri _baseUri;
  final KnightForgeIdTokenProvider? _idTokenProvider;
  final Duration timeout;

  Uri _uri(String path, [Map<String, String>? queryParameters]) {
    final relativePath = path.startsWith('/') ? path.substring(1) : path;
    return _baseUri.resolve(relativePath).replace(queryParameters: queryParameters);
  }

  Future<Map<String, dynamic>> _request(
    String method,
    String path, {
    Map<String, String>? queryParameters,
    Object? body,
    bool requireAuth = false,
    bool allowOptionalAuth = false,
  }) async {
    final headers = <String, String>{'Accept': 'application/json'};
    if (body != null) headers['Content-Type'] = 'application/json';

    if (requireAuth || allowOptionalAuth) {
      final token = await _idTokenProvider?.call();
      if (requireAuth && (token == null || token.isEmpty)) {
        throw const KnightForgeApiException(401, 'Sign in to your Knight Forge account first.');
      }
      if (token != null && token.isNotEmpty) headers['Authorization'] = 'Bearer $token';
    }

    final request = http.Request(method, _uri(path, queryParameters))..headers.addAll(headers);
    if (body != null) request.body = jsonEncode(body);

    final streamedResponse = await _httpClient.send(request).timeout(timeout);
    final response = await http.Response.fromStream(streamedResponse).timeout(timeout);
    if (response.statusCode == 204) return const <String, dynamic>{};

    final Object? decoded;
    try {
      decoded = jsonDecode(utf8.decode(response.bodyBytes));
    } on FormatException {
      throw KnightForgeApiException(
        response.statusCode,
        response.statusCode >= 400
            ? 'The API returned an unreadable error.'
            : 'Invalid JSON response.',
      );
    }

    if (decoded is! Map<String, dynamic>) {
      throw KnightForgeApiException(response.statusCode, 'Expected a JSON object response.');
    }
    if (response.statusCode < 200 || response.statusCode >= 300) {
      final message = decoded['error'];
      throw KnightForgeApiException(
        response.statusCode,
        message is String ? message : 'The request failed.',
      );
    }
    return decoded;
  }

  Future<KnightForgeApiHealth> health() async {
    return KnightForgeApiHealth.fromJson(await _request('GET', '/healthz'));
  }

  Future<List<Map<String, dynamic>>> puzzles({int limit = 30}) async {
    if (limit < 1 || limit > 100) throw RangeError.range(limit, 1, 100, 'limit');
    final json = await _request('GET', '/api/v1/puzzles', queryParameters: {'limit': '$limit'});
    return _objectList(json, 'puzzles');
  }

  Future<Map<String, dynamic>> dailyPuzzle({DateTime? date}) {
    return _request(
      'GET',
      '/api/v1/puzzles/daily',
      queryParameters: date == null ? null : {'date': _dateOnly(date.toUtc())},
    );
  }

  Future<Map<String, dynamic>> puzzle(String id) {
    return _request('GET', '/api/v1/puzzles/${Uri.encodeComponent(id)}');
  }

  Future<Map<String, dynamic>> submitPuzzleAttempt(String puzzleId, List<String> moves) {
    return _request(
      'POST',
      '/api/v1/puzzles/${Uri.encodeComponent(puzzleId)}/attempt',
      body: {'moves': moves},
      requireAuth: true,
    );
  }

  Future<Map<String, dynamic>> puzzleProgress() async {
    return _request('GET', '/api/v1/puzzles/progress', requireAuth: true);
  }

  Future<List<Map<String, dynamic>>> tournaments({String? status}) async {
    final json = await _request(
      'GET',
      '/api/v1/tournaments',
      queryParameters: status == null ? null : {'status': status},
    );
    return _objectList(json, 'tournaments');
  }

  Future<Map<String, dynamic>> getTournament(String id) {
    return _request('GET', '/api/v1/tournaments/${Uri.encodeComponent(id)}');
  }

  Future<Map<String, dynamic>> createTournament({
    required String title,
    String description = '',
    required DateTime startsAt,
    required int initialSeconds,
    int incrementSeconds = 0,
    required int maxPlayers,
  }) {
    return _request(
      'POST',
      '/api/v1/tournaments',
      requireAuth: true,
      body: {
        'title': title,
        'description': description,
        'startsAt': startsAt.toUtc().toIso8601String(),
        'timeControl': {'initialSeconds': initialSeconds, 'incrementSeconds': incrementSeconds},
        'maxPlayers': maxPlayers,
      },
    );
  }

  Future<Map<String, dynamic>> joinTournament(String id) {
    return _request(
      'POST',
      '/api/v1/tournaments/${Uri.encodeComponent(id)}/join',
      requireAuth: true,
    );
  }

  Future<List<Map<String, dynamic>>> studies() async {
    final json = await _request('GET', '/api/v1/studies', allowOptionalAuth: true);
    return _objectList(json, 'studies');
  }

  Future<Map<String, dynamic>> getStudy(String id) {
    return _request('GET', '/api/v1/studies/${Uri.encodeComponent(id)}', allowOptionalAuth: true);
  }

  Future<Map<String, dynamic>> createStudy({
    required String title,
    required String pgn,
    String visibility = 'private',
  }) {
    return _request(
      'POST',
      '/api/v1/studies',
      requireAuth: true,
      body: {'title': title, 'pgn': pgn, 'visibility': visibility},
    );
  }

  Future<Map<String, dynamic>> updateStudy({
    required String id,
    required int revision,
    String? title,
    String? pgn,
    String? visibility,
  }) {
    final patch = <String, dynamic>{'revision': revision};
    if (title != null) patch['title'] = title;
    if (pgn != null) patch['pgn'] = pgn;
    if (visibility != null) patch['visibility'] = visibility;
    return _request(
      'PATCH',
      '/api/v1/studies/${Uri.encodeComponent(id)}',
      requireAuth: true,
      body: patch,
    );
  }

  Future<void> deleteStudy(String id) async {
    await _request('DELETE', '/api/v1/studies/${Uri.encodeComponent(id)}', requireAuth: true);
  }

  Future<KnightForgeApiOverview> overview() async {
    final healthFuture = health();
    final puzzlesFuture = puzzles(limit: 100);
    final tournamentsFuture = tournaments(status: 'open');
    final studiesFuture = studies();
    final apiHealth = await healthFuture;
    final puzzleRows = await puzzlesFuture;
    final tournamentRows = await tournamentsFuture;
    final studyRows = await studiesFuture;
    return KnightForgeApiOverview(
      health: apiHealth,
      puzzleCount: puzzleRows.length,
      openTournamentCount: tournamentRows.length,
      visibleStudyCount: studyRows.length,
    );
  }
}

List<Map<String, dynamic>> _objectList(Map<String, dynamic> json, String key) {
  final value = json[key];
  if (value is! List<Object?>) throw FormatException('$key must be a JSON list.');
  return value
      .map((row) {
        if (row is! Map<String, dynamic>) throw FormatException('$key entries must be objects.');
        return row;
      })
      .toList(growable: false);
}

String _requiredString(Map<String, dynamic> json, String key) {
  final value = json[key];
  if (value is! String) throw FormatException('$key must be a string.');
  return value;
}

String _dateOnly(DateTime date) {
  final month = date.month.toString().padLeft(2, '0');
  final day = date.day.toString().padLeft(2, '0');
  return '${date.year}-$month-$day';
}

final knightForgeApiBaseUriProvider = Provider<Uri>((Ref ref) {
  return Uri.parse(_defaultApiBaseUrl);
}, name: 'KnightForgeApiBaseUriProvider');

final knightForgeIdTokenProvider = Provider<KnightForgeIdTokenProvider?>((Ref ref) {
  final auth = ref.watch(knightForgeFirebaseAuthProvider);
  if (auth == null) return null;
  return () async {
    final user = auth.currentUser;
    return user == null ? null : await user.getIdToken();
  };
}, name: 'KnightForgeIdTokenProvider');

final knightForgeHttpClientProvider = Provider<http.Client>((Ref ref) {
  final client = http.Client();
  ref.onDispose(client.close);
  return client;
}, name: 'KnightForgeHttpClientProvider');

final knightForgeApiClientProvider = Provider<KnightForgeApiClient>((Ref ref) {
  return KnightForgeApiClient(
    httpClient: ref.watch(knightForgeHttpClientProvider),
    baseUri: ref.watch(knightForgeApiBaseUriProvider),
    idTokenProvider: ref.watch(knightForgeIdTokenProvider),
  );
}, name: 'KnightForgeApiClientProvider');

final knightForgeApiOverviewProvider = FutureProvider.autoDispose<KnightForgeApiOverview>((
  Ref ref,
) {
  ref.watch(knightForgeAuthStateProvider);
  return ref.watch(knightForgeApiClientProvider).overview();
}, name: 'KnightForgeApiOverviewProvider');

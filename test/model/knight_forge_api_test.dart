import 'dart:convert';

import 'package:flutter_test/flutter_test.dart';
import 'package:http/http.dart' as http;
import 'package:http/testing.dart';
import 'package:lichess_mobile/src/model/knight_forge_api.dart';

void main() {
  group('KnightForgeApiClient', () {
    test('lists public puzzles with the configured limit', () async {
      final mockClient = MockClient((request) async {
        expect(request.method, 'GET');
        expect(request.url.path, '/api/v1/puzzles');
        expect(request.url.queryParameters['limit'], '12');
        return http.Response(
          jsonEncode({
            'puzzles': [
              {
                'id': 'fork-1',
                'rating': 1200,
                'themes': ['fork'],
              },
            ],
          }),
          200,
          headers: {'content-type': 'application/json'},
        );
      });
      final client = KnightForgeApiClient(
        httpClient: mockClient,
        baseUri: Uri.parse('https://api.example.test'),
      );
      addTearDown(mockClient.close);

      final puzzles = await client.puzzles(limit: 12);
      expect(puzzles, hasLength(1));
      expect(puzzles.single['id'], 'fork-1');
    });

    test('does not send protected requests without a Firebase ID token', () async {
      var requestSent = false;
      final mockClient = MockClient((request) async {
        requestSent = true;
        return http.Response('{}', 200);
      });
      final client = KnightForgeApiClient(
        httpClient: mockClient,
        baseUri: Uri.parse('https://api.example.test'),
      );
      addTearDown(mockClient.close);

      await expectLater(
        client.submitPuzzleAttempt('fork-1', ['e2e4']),
        throwsA(
          isA<KnightForgeApiException>().having((error) => error.statusCode, 'statusCode', 401),
        ),
      );
      expect(requestSent, isFalse);
    });

    test('sends Firebase ID tokens as Bearer auth for puzzle attempts', () async {
      final mockClient = MockClient((request) async {
        expect(request.method, 'POST');
        expect(request.url.path, '/api/v1/puzzles/fork-1/attempt');
        expect(request.headers['authorization'], 'Bearer firebase-id-token');
        expect(jsonDecode(request.body), {
          'moves': ['e2e4', 'e7e5'],
        });
        return http.Response(
          jsonEncode({'attemptId': 'attempt-1', 'correct': true, 'solved': true}),
          200,
          headers: {'content-type': 'application/json'},
        );
      });
      final client = KnightForgeApiClient(
        httpClient: mockClient,
        baseUri: Uri.parse('https://api.example.test'),
        idTokenProvider: () async => 'firebase-id-token',
      );
      addTearDown(mockClient.close);

      final result = await client.submitPuzzleAttempt('fork-1', ['e2e4', 'e7e5']);
      expect(result['solved'], isTrue);
    });

    test('rejects non-HTTPS production API origins', () {
      expect(
        () => KnightForgeApiClient(
          httpClient: MockClient((_) async => http.Response('{}', 200)),
          baseUri: Uri.parse('http://api.example.test'),
        ),
        throwsArgumentError,
      );
    });
  });
}

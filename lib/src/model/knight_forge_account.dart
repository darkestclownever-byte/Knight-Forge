import 'package:cloud_firestore/cloud_firestore.dart';
import 'package:firebase_auth/firebase_auth.dart';
import 'package:firebase_core/firebase_core.dart';
import 'package:flutter/foundation.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';

class KnightForgeProfile {
  const KnightForgeProfile({required this.uid, required this.displayName});

  final String uid;
  final String displayName;
}

/// The app uses a separate Firebase account for Knight Forge's own API and Firestore data.
/// It intentionally does not replace or modify the existing Lichess OAuth account.
class KnightForgeAccountRepository {
  const KnightForgeAccountRepository(this._firestore);

  final FirebaseFirestore _firestore;

  DocumentReference<Map<String, dynamic>> _profileDocument(String uid) {
    return _firestore.collection('users').doc(uid);
  }

  Future<KnightForgeProfile> getOrCreateProfile(User user) async {
    final document = _profileDocument(user.uid);
    final fallbackName = _fallbackName(user);

    return _firestore.runTransaction((transaction) async {
      final snapshot = await transaction.get(document);
      if (!snapshot.exists) {
        transaction.set(document, {
          'displayName': fallbackName,
          'createdAt': FieldValue.serverTimestamp(),
          'updatedAt': FieldValue.serverTimestamp(),
        });
        return KnightForgeProfile(uid: user.uid, displayName: fallbackName);
      }

      final data = snapshot.data();
      final savedName = data?['displayName'];
      final displayName = savedName is String && savedName.trim().isNotEmpty
          ? savedName.trim()
          : fallbackName;
      return KnightForgeProfile(uid: user.uid, displayName: displayName);
    });
  }

  Future<void> updateDisplayName(String uid, String displayName) async {
    final normalizedName = displayName.trim();
    if (normalizedName.isEmpty || normalizedName.length > 40) {
      throw ArgumentError.value(displayName, 'displayName', 'Use 1 to 40 characters.');
    }
    await _profileDocument(uid).set({
      'displayName': normalizedName,
      'updatedAt': FieldValue.serverTimestamp(),
    }, SetOptions(merge: true));
  }

  static String _fallbackName(User user) {
    final authName = user.displayName?.trim();
    if (authName != null && authName.isNotEmpty) return authName;
    final email = user.email;
    if (email != null && email.contains('@')) return email.split('@').first;
    return 'Knight';
  }
}

/// The Knight Forge Firebase project is configured only for Play Store Android. Do not reuse the
/// existing Lichess Firebase app on iOS, or expose these APIs in Firebase-free builds such as
/// F-Droid.
bool get _isKnightForgeFirebaseAvailable =>
    defaultTargetPlatform == TargetPlatform.android &&
    Firebase.apps.isNotEmpty &&
    Firebase.app().options.projectId == 'knight-forge';

final knightForgeFirebaseAuthProvider = Provider<FirebaseAuth?>((Ref ref) {
  if (!_isKnightForgeFirebaseAvailable) return null;
  return FirebaseAuth.instance;
}, name: 'KnightForgeFirebaseAuthProvider');

final knightForgeAuthStateProvider = StreamProvider.autoDispose<User?>((Ref ref) {
  final auth = ref.watch(knightForgeFirebaseAuthProvider);
  return auth?.authStateChanges() ?? Stream<User?>.value(null);
}, name: 'KnightForgeAuthStateProvider');

final knightForgeFirestoreProvider = Provider<FirebaseFirestore?>((Ref ref) {
  if (!_isKnightForgeFirebaseAvailable) return null;
  return FirebaseFirestore.instance;
}, name: 'KnightForgeFirestoreProvider');

final knightForgeAccountRepositoryProvider = Provider<KnightForgeAccountRepository?>((Ref ref) {
  final firestore = ref.watch(knightForgeFirestoreProvider);
  return firestore == null ? null : KnightForgeAccountRepository(firestore);
}, name: 'KnightForgeAccountRepositoryProvider');

final knightForgeProfileProvider = FutureProvider.autoDispose.family<KnightForgeProfile, User>((
  Ref ref,
  User user,
) async {
  final repository = ref.watch(knightForgeAccountRepositoryProvider);
  if (repository == null) {
    throw StateError('Firebase is not initialized in this build.');
  }
  return repository.getOrCreateProfile(user);
}, name: 'KnightForgeProfileProvider');

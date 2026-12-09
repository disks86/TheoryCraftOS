// Tests of SshPrivateKey beyond the key files (part of tests/SshFtpTest.cpp, which includes this before its main()): the agent protocol's
// form of a key, certificates, security keys with the software authenticator of tests/SoftSecurityKey.hpp behind CTAPHID, and logins of
// the newer key kinds at the fake server.

static const SshKeyVector* find_key_vector(const std::string& name) {
  for (const SshKeyVector& v : kSshKeyVectors)
    if (name == v.name) return &v;
  printf("FAILED: no key vector \"%s\"\n", name.c_str());
  ++g_failed;
  return nullptr;
}

static bool blob_is(const SshPrivateKey& key, TestAllocator& a, const char* expected, uint32_t size, bool plain) {
  ByteBuffer blob(a);
  if (!(plain ? key.plain_public_blob(&blob) : key.public_blob(&blob))) return false;
  return blob.size() == size && memcmp(blob.view().data(), expected, size) == 0;
}

// ---------------------------------------------------------------------------------------------------------------------------------------- the agent's form

static void test_ssh_agent_form() {
  TestAllocator a;
  enroll_security_keys();
  set_security_key_device(&g_direct_device);
  {
    int forms = 0;
    for (const SshAgentVector& v : kSshAgentVectors) {
      std::string name = v.key;
      const bool certified = name.size() > 6 && name.compare(name.size() - 6, 6, " +cert") == 0;
      if (certified) name.resize(name.size() - 6);
      const bool security_key = name.compare(0, 3, "sk-") == 0;
      const SshKeyVector* file = find_key_vector(name);
      if (!file) continue;
      const fakessh::Bytes wire(v.bytes, v.bytes + v.size);
      // Read: the key, and the reader right behind it.
      SharedPointer<SshPrivateKey> key;
      {
        ByteReader in(fakessh::view(wire));
        const Status s = SshPrivateKey::parse_agent(in, a, &key);
        if (s != Status::Ok) printf("agent form \"%s\": %s\n", v.key, filesystem::status_name(s));
        CHECK(s == Status::Ok && key && in.ok() && in.at_end());
      }
      if (!key) continue;
      ++forms;
      CHECK(blob_is(*key, a, file->public_blob, file->public_size, true));
      CHECK(key->plain_algorithm().equals(file->algorithm) && key->bits() == file->bits && key->has_certificate() == certified);
      CHECK(signs_well(*key, a));
      // Written: the same bytes again. A key read from its file writes them too.
      {
        ByteBuffer out(a);
        CHECK(key->serialize_agent(&out));
        CHECK(out.size() == wire.size() && memcmp(out.view().data(), wire.data(), wire.size()) == 0);
      }
      if (!certified) {
        SharedPointer<SshPrivateKey> from_file = vector_key(name.c_str(), a, nullptr);
        ByteBuffer out(a);
        CHECK(from_file && from_file->serialize_agent(&out));
        CHECK(out.size() == wire.size() && memcmp(out.view().data(), wire.data(), wire.size()) == 0);
      } else {
        SshCertificate says;
        CHECK(key->certificate(&says) && says.key_id.equals("alice's key") && says.type == SshCertificate::kUser && says.principal_count() == 2);
        CHECK(key->algorithm().ends_with("-cert-v01@openssh.com") && !blob_is(*key, a, file->public_blob, file->public_size, false));
      }
      {   // on the wire a comment follows (and whatever else): the reader stops where the key ends
        fakessh::Bytes more = wire;
        const fakessh::Bytes comment = fakessh::Writer().str("me@here").b;
        more.insert(more.end(), comment.begin(), comment.end());
        ByteReader in(fakessh::view(more));
        SharedPointer<SshPrivateKey> again;
        CHECK(SshPrivateKey::parse_agent(in, a, &again) == Status::Ok && again && in.position() == wire.size() && in.remaining() == comment.size());
      }
      // Cut short anywhere it is not a key.
      const size_t step = wire.size() > 700 ? 13 : 1;   // (an RSA key takes its time)
      int bad = 0;
      for (size_t n = 0; n < wire.size(); n += (n + 64 > wire.size() ? 1 : step)) {
        ByteReader in(ConstByteView(wire.data(), n));
        SharedPointer<SshPrivateKey> cut;
        const Status s = SshPrivateKey::parse_agent(in, a, &cut);
        bad += s == Status::Ok || cut;
      }
      CHECK(bad == 0);
      // With a bit wrong it is refused, or still the same key (a bit of an RSA key's d and iqmp cannot be wrong without notice, but a
      // number may come with a zero byte too many). A security key has only its handle, which nothing here can check.
      int wrong = 0, refused = 0, signed_with = 0;
      for (size_t at = 0; at < wire.size(); at += step) {
        fakessh::Bytes flipped = wire;
        flipped[at] ^= static_cast<uint8_t>(1u << (at % 8));
        ByteReader in(fakessh::view(flipped));
        SharedPointer<SshPrivateKey> other;
        const Status s = SshPrivateKey::parse_agent(in, a, &other);
        if (s != Status::Ok) {
          ++refused;
          wrong += static_cast<bool>(other);
          continue;
        }
        if (security_key) continue;
        if (!other || !blob_is(*other, a, file->public_blob, file->public_size, true) || (++signed_with % 8 == 0 && !signs_well(*other, a))) {
          printf("agent form \"%s\": bit flipped in byte %zu gives another key\n", v.key, at);
          ++wrong;
        }
      }
      CHECK(wrong == 0 && refused > 0);
    }
    CHECK(forms == static_cast<int>(sizeof kSshAgentVectors / sizeof kSshAgentVectors[0]) && forms >= 15);
    // Key types that are not read, and nothing at all.
    for (const char* type : {"ssh-ed448", "ssh-xmss@openssh.com", "ssh-ed448-cert-v01@openssh.com", "ssh-rsa1"}) {
      const fakessh::Bytes wire = fakessh::Writer().str(type).str("whatever follows").b;
      ByteReader in(fakessh::view(wire));
      SharedPointer<SshPrivateKey> key;
      CHECK(SshPrivateKey::parse_agent(in, a, &key) == Status::Unsupported && !key);
    }
    ByteReader empty;
    SharedPointer<SshPrivateKey> key;
    CHECK(SshPrivateKey::parse_agent(empty, a, &key) == Status::Corrupt && !key);
    ByteReader failed(ConstByteView(reinterpret_cast<const uint8_t*>("ab"), 2));
    failed.take(5);
    CHECK(SshPrivateKey::parse_agent(failed, a, &key) == Status::Corrupt && !key);
  }
  set_security_key_device(nullptr);
  CHECK(a.live == 0);
}

// ---------------------------------------------------------------------------------------------------------------------------------------- certificates

// What a server does with a certificate login's signature: the certificate checked by the fake server's own reader, then the signature
// (of the plain kind) by the certified key.
static bool certificate_signature_good(const SshPrivateKey& key, TestAllocator& a, StringView algorithm, const fakessh::Bytes& authority) {
  CountingRandom random;
  const fakessh::Bytes data = {9, 8, 7, 6, 5};
  ByteBuffer blob(a), signature(a);
  if (!key.public_blob(&blob) || !key.can_sign(algorithm) || !key.sign(algorithm, fakessh::view(data), random, &signature)) return false;
  fakessh::Certificate cert;
  if (!fakessh::parse_certificate(bytes_from(blob.view()), &cert) || !cert.signature_good || cert.authority != authority) return false;
  const fakessh::Bytes signed_with = bytes_from(signature.view());
  fakessh::Reader r(signed_with);
  const std::string format = r.text();
  return format.find("cert") == std::string::npos && fakessh::verify_user_signature(format, cert.key, signed_with, data);
}

static void test_ssh_certificates() {
  TestAllocator a;
  enroll_security_keys();
  set_security_key_device(&g_direct_device);
  {
    int good = 0;
    for (const SshCertVector& v : kSshCertVectors) {
      SharedPointer<SshPrivateKey> key = vector_key(v.key, a, nullptr);
      const SshKeyVector* file = find_key_vector(v.key);
      if (!key || !file) continue;
      const std::string text(v.file, v.file_size);
      const Status s = key->set_certificate(ConstByteView(reinterpret_cast<const uint8_t*>(v.file), v.file_size));
      if (s != v.status) printf("certificate \"%s\": %s\n", v.name, filesystem::status_name(s));
      CHECK(s == v.status);
      CHECK(key->has_certificate() == (s == Status::Ok));
      if (s != Status::Ok) {   // the key is what it was
        CHECK(key->algorithm().equals(file->algorithm) && blob_is(*key, a, file->public_blob, file->public_size, false) && signs_well(*key, a));
        SshCertificate none;
        CHECK(!key->certificate(&none));
        continue;
      }
      ++good;
      // The key is now its certificate: the type, the blob, what it says.
      const std::string plain = file->algorithm;
      const std::string expected_type = (plain.compare(0, 3, "sk-") == 0 ? plain.substr(0, plain.find('@')) : plain) + "-cert-v01@openssh.com";
      CHECK(key->algorithm().equals(StringView(expected_type.data(), expected_type.size())) && key->plain_algorithm().equals(file->algorithm));
      CHECK(blob_is(*key, a, v.blob, v.blob_size, false) && blob_is(*key, a, file->public_blob, file->public_size, true));
      uint8_t print[32], expect[32];
      crypto::hash(crypto::HashKind::Sha256, ConstByteView(reinterpret_cast<const uint8_t*>(file->public_blob), file->public_size), expect);
      CHECK(key->fingerprint(print) && memcmp(print, expect, 32) == 0);
      SshCertificate says;
      CHECK(key->certificate(&says));
      CHECK(says.serial == v.serial && says.type == SshCertificate::kUser && says.key_id.equals(v.key_id) && says.valid_after == v.valid_after && says.valid_before == v.valid_before);
      CHECK(says.signature_key.size() == v.authority_size && memcmp(says.signature_key.data(), v.authority, v.authority_size) == 0);
      std::string principals;
      for (uint32_t i = 0; i < says.principal_count(); ++i) {
        if (i) principals += ',';
        principals.append(says.principal(i).data(), says.principal(i).size());
      }
      CHECK(principals == v.principals && says.principal(says.principal_count()).empty());
      CHECK((v.valid_after == 0 || !says.valid_at(v.valid_after - 1)) && says.valid_at(v.valid_after) && !says.valid_at(v.valid_before) && says.valid_at(v.valid_before - 1));
      // What it offers a server, and that every one of those signatures is good.
      const fakessh::Bytes authority(v.authority, v.authority + v.authority_size);
      StringView names[3];
      const bool rsa = key->kind() == SshPrivateKey::Kind::Rsa;
      CHECK(key->signature_algorithms(false, "", names) == (rsa ? 2u : 1u));
      if (rsa) {
        CHECK(names[0].equals("rsa-sha2-256-cert-v01@openssh.com") && names[1].equals("ssh-rsa-cert-v01@openssh.com"));
        CHECK(key->signature_algorithms(true, "ssh-ed25519,rsa-sha2-512,rsa-sha2-256", names) == 2 && names[0].equals("rsa-sha2-512-cert-v01@openssh.com") &&
              names[1].equals("rsa-sha2-256-cert-v01@openssh.com"));
        CHECK(key->signature_algorithms(true, "ssh-rsa", names) == 1 && names[0].equals("ssh-rsa-cert-v01@openssh.com"));
        CHECK(key->signature_algorithms(true, "ssh-ed25519", names) == 0);
        for (const char* algorithm : {"rsa-sha2-512-cert-v01@openssh.com", "rsa-sha2-256-cert-v01@openssh.com", "ssh-rsa-cert-v01@openssh.com"})
          CHECK(certificate_signature_good(*key, a, algorithm, authority));
      } else {
        CHECK(names[0].equals(key->algorithm()) && certificate_signature_good(*key, a, names[0], authority));
        CHECK(key->signature_algorithms(true, "nothing-of-ours", names) == 1);
      }
      CHECK(signs_well(*key, a));   // (the plain names still sign)
      CHECK(!key->can_sign("ssh-ed448-cert-v01@openssh.com") && !key->can_sign(""));
      // Cut short, the file is no certificate (up to where the comment starts); with a bit wrong it is refused, or the same certificate
      // (a bit that base64 does not use, or one in the comment).
      const size_t second_space = text.find(' ', text.find(' ', text.find("-cert-v01")) + 1);
      const size_t body_end = second_space == std::string::npos ? text.size() : second_space;
      const size_t step = text.size() > 1500 ? 9 : 3;
      if (text[0] != 0 && text[0] != '#') {
        int bad = 0;
        SharedPointer<SshPrivateKey> other = vector_key(v.key, a, nullptr);
        for (size_t n = 1; n < body_end; n += step) {
          const bool taken = other->set_certificate(ConstByteView(reinterpret_cast<const uint8_t*>(text.data()), n)) == Status::Ok || other->has_certificate();
          // (Without the '=' that fills up its base64, it is still the whole certificate.)
          const bool whole = text.find_first_not_of("=\r\n", n) >= body_end;
          if (taken && whole) CHECK(blob_is(*other, a, v.blob, v.blob_size, false));
          if (taken && !whole) printf("certificate \"%s\": taken when cut to %zu of %zu bytes\n", v.name, n, text.size());
          bad += taken && !whole;
          if (other->has_certificate()) CHECK(other->set_certificate(ConstByteView()) == Status::Ok);
        }
        CHECK(bad == 0);
      }
      int wrong = 0, refused = 0;
      SharedPointer<SshPrivateKey> other = vector_key(v.key, a, nullptr);
      for (size_t at = 0; at < text.size(); at += step) {
        std::string flipped = text;
        flipped[at] = static_cast<char>(flipped[at] ^ (1 << (at % 7)));
        const Status flipped_status = other->set_certificate(ConstByteView(reinterpret_cast<const uint8_t*>(flipped.data()), flipped.size()));
        if (flipped_status != Status::Ok) {
          ++refused;
          // (A certificate that was there stays when a new one is refused.)
          continue;
        }
        wrong += !blob_is(*other, a, v.blob, v.blob_size, false);
      }
      CHECK(wrong == 0 && refused > 0);
      // Taken off again.
      CHECK(key->set_certificate(ConstByteView()) == Status::Ok && !key->has_certificate() && key->algorithm().equals(file->algorithm));
      CHECK(!key->can_sign(StringView(expected_type.data(), expected_type.size())));
    }
    CHECK(good >= 15);
    // Not certificates at all.
    SharedPointer<SshPrivateKey> key = vector_key("ed25519 openssh", a, nullptr);
    for (const char* text : {"ssh-ed25519-cert-v01@openssh.com", "ssh-ed25519-cert-v01@openssh.com ", "ssh-ed25519-cert-v01@openssh.com !!!!", "\n\n", "# only a comment\n", "x"})
      CHECK(key->set_certificate(ConstByteView(reinterpret_cast<const uint8_t*>(text), strlen(text))) == Status::Corrupt && !key->has_certificate());
  }
  set_security_key_device(nullptr);
  CHECK(a.live == 0);
}

// ---------------------------------------------------------------------------------------------------------------------------------------- security keys

static softkey::Bytes sk_handle(const char* key_name) {
  for (const SshSkVector& v : kSshSkVectors)
    if (strcmp(v.key, key_name) == 0) return softkey::Bytes(v.handle, v.handle + v.handle_size);
  return {};
}

// A signature by `key` through `device`, checked as a server checks it. The status, and through *flags and *counter what the signature says.
static Status sk_sign(const SshPrivateKey& key, TestAllocator& a, uint8_t* flags = nullptr, uint32_t* counter = nullptr) {
  CountingRandom random;
  const fakessh::Bytes data = {0x73, 0x6B, 1, 2, 3};
  ByteBuffer signature(a), blob(a);
  const Status s = key.try_sign(key.plain_algorithm(), fakessh::view(data), random, &signature);
  if (s != Status::Ok) {
    CHECK(signature.size() == 0);   // nothing half made
    return s;
  }
  CHECK(key.plain_public_blob(&blob));
  const std::string algorithm(key.plain_algorithm().data(), key.plain_algorithm().size());
  const fakessh::Bytes sig = bytes_from(signature.view());
  // (The fake server wants the touch; a key made with no-touch-required is checked by the library's own verifier alone.)
  if (key.sk_flags() & SshPrivateKey::kSkUserPresence) CHECK(fakessh::verify_user_signature(algorithm, bytes_from(blob.view()), sig, data));
  CHECK(ssh_signature_valid(blob.view(), signature.view(), fakessh::view(data)));
  if (flags) *flags = sig[sig.size() - 5];
  if (counter) *counter = (uint32_t{sig[sig.size() - 4]} << 24) | (uint32_t{sig[sig.size() - 3]} << 16) | (uint32_t{sig[sig.size() - 2]} << 8) | sig[sig.size() - 1];
  return Status::Ok;
}

static void test_security_keys() {
  TestAllocator a;
  enroll_security_keys();
  {
    SharedPointer<SshPrivateKey> ed = vector_key("sk-ed25519 openssh", a, nullptr), ec = vector_key("sk-ecdsa openssh", a, nullptr),
                                 pin = vector_key("sk-ed25519 verify-required openssh", a, nullptr), plain = vector_key("ed25519 openssh", a, nullptr);
    CHECK(ed && ec && pin && plain);
    if (!ed || !ec || !pin || !plain) return;
    // What the file said.
    CHECK(ed->kind() == SshPrivateKey::Kind::SkEd25519 && ed->is_security_key() && ed->sk_application().equals("ssh:") && ed->sk_flags() == SshPrivateKey::kSkUserPresence);
    CHECK(ec->kind() == SshPrivateKey::Kind::SkEcdsaP256 && ec->is_security_key() && ec->sk_application().equals("ssh:") && ec->bits() == 256);
    const softkey::Bytes ed_handle = sk_handle("sk-ed25519 openssh"), ec_handle = sk_handle("sk-ecdsa openssh");
    CHECK(ed->sk_key_handle().size() == ed_handle.size() && memcmp(ed->sk_key_handle().data(), ed_handle.data(), ed_handle.size()) == 0);
    CHECK(ec->sk_key_handle().size() == ec_handle.size() && memcmp(ec->sk_key_handle().data(), ec_handle.data(), ec_handle.size()) == 0);
    CHECK(pin->sk_flags() == (SshPrivateKey::kSkUserPresence | SshPrivateKey::kSkUserVerification));
    CHECK(!plain->is_security_key() && plain->sk_application().empty() && plain->sk_key_handle().empty() && plain->sk_flags() == 0);
    // No authenticator: nothing can sign in its place, and nothing pretends to.
    set_security_key_device(nullptr);
    CHECK(sk_sign(*ed, a) == Status::Unsupported && sk_sign(*ec, a) == Status::Unsupported);
    {
      CountingRandom random;
      ByteBuffer signature(a);
      const uint8_t data[3] = {1, 2, 3};
      CHECK(!ed->sign("sk-ssh-ed25519@openssh.com", ConstByteView(data, 3), random, &signature) && signature.size() == 0);
      CHECK(ed->try_sign("ssh-ed25519", ConstByteView(data, 3), random, &signature) == Status::InvalidArgument);
    }

    // The system's authenticator, asked directly.
    softkey::Authenticator chip;
    chip.enroll(ed_handle, true);
    chip.enroll(ec_handle, false);
    softkey::DirectDevice direct(chip);
    set_security_key_device(&direct);
    uint8_t flags = 0;
    uint32_t counter = 0, next = 0;
    CHECK(sk_sign(*ed, a, &flags, &counter) == Status::Ok && flags == 1 && counter == 42);
    CHECK(sk_sign(*ec, a, &flags, &next) == Status::Ok && flags == 1 && next == 43);
    direct.present = false;
    CHECK(sk_sign(*ed, a) == Status::Unsupported);   // unplugged
    direct.present = true;
    set_security_key_device(nullptr);
    CHECK(sk_sign(*ed, a) == Status::Unsupported);

    // The same through CTAPHID, the key's own device set: an authenticator with CTAP2 and U2F.
    {
      softkey::HidTransport usb(chip);
      CtapHidDevice device(a, usb, 7);
      ed->set_security_key_device(&device);
      ec->set_security_key_device(&device);
      pin->set_security_key_device(&device);
      chip.touch_after = 3;   // (three keepalives, then the touch)
      CHECK(sk_sign(*ed, a, &flags, &counter) == Status::Ok && flags == 1 && counter == 44);
      CHECK(sk_sign(*ec, a, &flags, &counter) == Status::Ok && flags == 1 && counter == 45);
      CHECK(usb.inits == 1 && usb.requests == 2 && usb.seen.size() == 2 && usb.seen[0] == "getAssertion rp=ssh: up" && usb.seen[1] == "getAssertion rp=ssh: up");
      CHECK(device.capabilities() == 0x05 && device.protocol_version() == 2);
      // A key that wants a PIN is not asked for at all (the authenticator would count a failed try).
      CHECK(sk_sign(*pin, a) == Status::Unsupported && usb.requests == 2);
      // Nobody touches it: given up after the time limit, and the request is taken back.
      chip.touch_after = -1;
      device.set_timeouts(1500, 500);
      CHECK(sk_sign(*ed, a) == Status::AccessDenied && usb.cancels == 1 && usb.waited_ms >= 1500 && usb.waited_ms < 2500);
      chip.touch_after = 0;
      CHECK(sk_sign(*ed, a, &flags, &counter) == Status::Ok && counter == 46);   // (and it works again afterwards)
      // Busy with another client, then free; traffic of another channel in between.
      usb.busy = 3;
      usb.noise = true;
      CHECK(sk_sign(*ec, a, &flags, &counter) == Status::Ok && counter == 47);
      usb.noise = false;
      // Another authenticator's key.
      softkey::Authenticator stranger;
      softkey::HidTransport other_usb(stranger);
      CtapHidDevice other_device(a, other_usb, 8);
      ed->set_security_key_device(&other_device);
      CHECK(sk_sign(*ed, a) == Status::AccessDenied && stranger.signatures == 0);
      ed->set_security_key_device(&device);
      // An authenticator that signs something else (or holds another key under the handle): not sent on.
      chip.wrong_signature = true;
      CHECK(sk_sign(*ed, a) == Status::IoError && sk_sign(*ec, a) == Status::IoError);
      chip.wrong_signature = false;
      // Extension data in what it signed: SSH's signature has no room for it.
      usb.extensions = true;
      CHECK(sk_sign(*ed, a) == Status::IoError);
      usb.extensions = false;
      usb.always_pin = true;
      CHECK(sk_sign(*ed, a) == Status::Unsupported);
      usb.always_pin = false;
      usb.ed25519_supported = false;
      CHECK(sk_sign(*ed, a) == Status::Unsupported && sk_sign(*ec, a) == Status::Ok);
      usb.ed25519_supported = true;
      // Answers cut short or with a bit wrong: an error, or (the bit was in a part nobody reads) a signature that is good. Never a wrong one.
      for (int cut = 1; cut < 120; cut += 3) {
        usb.short_by = cut;
        device.set_timeouts(600, 300);
        const Status s = sk_sign(*ec, a);
        if (s != Status::IoError && s != Status::AccessDenied) printf("answer short by %d: %s\n", cut, filesystem::status_name(s));
        CHECK(s == Status::IoError || s == Status::AccessDenied);
      }
      usb.short_by = 0;
      int refused = 0, passed = 0;
      for (SshPrivateKey* key : {ed.get(), ec.get()}) {
        for (size_t at = 0; at < 150; ++at) {
          usb.mangle = [at](softkey::Bytes& payload) { if (at < payload.size()) payload[at] ^= static_cast<uint8_t>(1u << (at % 8)); };
          const Status s = sk_sign(*key, a);   // (sk_sign() itself checks every signature that comes back)
          refused += s != Status::Ok;
          passed += s == Status::Ok;
        }
      }
      usb.mangle = nullptr;
      CHECK(refused > 150 && passed > 0);
      device.set_timeouts(30000, 3000);
      // Unplugged.
      usb.present = false;
      CHECK(sk_sign(*ed, a) == Status::Unsupported);
      usb.present = true;
      CHECK(sk_sign(*ed, a) == Status::Ok);
    }
    {   // an old authenticator: U2F only. It has no Ed25519, and is asked again and again until it was touched.
      softkey::HidTransport usb(chip);
      usb.ctap2 = false;
      CtapHidDevice device(a, usb, 9);
      ed->set_security_key_device(&device);
      ec->set_security_key_device(&device);
      chip.touch_after = 4;
      const uint32_t before = chip.counter;
      CHECK(sk_sign(*ec, a, &flags, &counter) == Status::Ok && flags == 1 && counter == before + 1);
      CHECK(usb.requests == 5 && usb.seen.back() == "u2f authenticate up" && device.capabilities() == 0x01);
      CHECK(sk_sign(*ed, a) == Status::Unsupported && usb.requests == 5);
      chip.touch_after = -1;
      device.set_timeouts(1000, 500);
      CHECK(sk_sign(*ec, a) == Status::AccessDenied);
      chip.touch_after = 0;
      softkey::Authenticator stranger;
      softkey::HidTransport other_usb(stranger);
      other_usb.ctap2 = false;
      CtapHidDevice other_device(a, other_usb, 10);
      ec->set_security_key_device(&other_device);
      CHECK(sk_sign(*ec, a) == Status::AccessDenied);
      ec->set_security_key_device(&device);
      // (Not by one byte: a U2F answer ends with the status 90 00, and what is missing of a report reads as zero.)
      for (int cut = 2; cut < 80; cut += 3) {
        usb.short_by = cut;
        device.set_timeouts(600, 300);
        const Status s = sk_sign(*ec, a);
        if (s != Status::IoError && s != Status::AccessDenied) printf("answer short by %d: %s\n", cut, filesystem::status_name(s));
        CHECK(s == Status::IoError || s == Status::AccessDenied);
      }
      usb.short_by = 0;
      int refused = 0;
      for (size_t at = 0; at < 80; ++at) {
        usb.mangle = [at](softkey::Bytes& payload) { if (at < payload.size()) payload[at] ^= static_cast<uint8_t>(1u << (at % 8)); };
        refused += sk_sign(*ec, a) != Status::Ok;
      }
      usb.mangle = nullptr;
      CHECK(refused > 60);
    }
    {   // an authenticator that says CBOR but has no getAssertion behind it: its U2F side signs for the ECDSA key
      softkey::HidTransport usb(chip);
      usb.mangle = [](softkey::Bytes& payload) { if (payload.size() > 30 && payload[0] == 0x00 && (payload[1] & 0xE0) == 0xA0) payload.assign(1, 0x01); };
      CtapHidDevice device(a, usb, 11);
      ec->set_security_key_device(&device);
      ed->set_security_key_device(&device);
      CHECK(sk_sign(*ec, a) == Status::Ok && usb.seen.back() == "u2f authenticate up");
      CHECK(sk_sign(*ed, a) == Status::Unsupported);
    }
    {   // a key made with no-touch-required: the authenticator is told not to wait, and the signature says nobody was there
      // (The key file is made here: the vector with another flags byte; the bytes before the handle are the same.)
      const SshKeyVector* v = find_key_vector("sk-ed25519 openssh");
      fakessh::Bytes wire;
      for (const SshAgentVector& form : kSshAgentVectors)
        if (strcmp(form.key, "sk-ed25519 openssh") == 0) wire.assign(form.bytes, form.bytes + form.size);
      CHECK(v && !wire.empty());
      const size_t flags_at = wire.size() - 4 - ed_handle.size() - 4 - 1;
      CHECK(wire[flags_at] == 1);
      wire[flags_at] = 0;
      ByteReader in(fakessh::view(wire));
      SharedPointer<SshPrivateKey> no_touch;
      CHECK(SshPrivateKey::parse_agent(in, a, &no_touch) == Status::Ok && no_touch && no_touch->sk_flags() == 0);
      softkey::HidTransport usb(chip);
      CtapHidDevice device(a, usb, 12);
      if (no_touch) {
        no_touch->set_security_key_device(&device);
        chip.touch_after = -1;   // (nobody will touch it, and nobody has to)
        CHECK(sk_sign(*no_touch, a, &flags, &counter) == Status::Ok && flags == 0 && usb.seen.back() == "getAssertion rp=ssh: no-up");
        chip.touch_after = 0;
      }
    }
    {   // a long key handle: the request takes several packets
      softkey::Bytes long_handle = ed_handle;
      long_handle.resize(36);
      softkey::Authenticator big;
      softkey::HidTransport usb(big);
      CtapHidDevice device(a, usb, 13);
      SecurityKeyAssertion assertion;
      softkey::Bytes handle(300, 0x5A);
      uint8_t digest[32] = {1, 2, 3};
      CHECK(device.get_assertion(SecurityKeyAlgorithm::Ed25519, "ssh:", fakessh::view(handle), digest, 1, &assertion) == Status::AccessDenied);
      CHECK(usb.largest_request > 300 && usb.seen.size() == 1);
      CHECK(device.get_assertion(SecurityKeyAlgorithm::Ed25519, "", fakessh::view(handle), digest, 1, &assertion) == Status::InvalidArgument);
      CHECK(device.get_assertion(SecurityKeyAlgorithm::Ed25519, "ssh:", ConstByteView(), digest, 1, &assertion) == Status::InvalidArgument);
    }
    ed->set_security_key_device(nullptr);
    ec->set_security_key_device(nullptr);
  }
  set_security_key_device(nullptr);
  CHECK(a.live == 0);
}

// ---------------------------------------------------------------------------------------------------------------------------------------- logins at the fake server

static const SshCertVector* find_cert_vector(const char* name) {
  for (const SshCertVector& v : kSshCertVectors)
    if (strcmp(v.name, name) == 0) return &v;
  printf("FAILED: no certificate vector \"%s\"\n", name);
  ++g_failed;
  return nullptr;
}

static void test_sftp_key_kind_logins() {
  TestAllocator a;
  enroll_security_keys();
  static const char* const kEverything = "ssh-ed25519,ecdsa-sha2-nistp256,ecdsa-sha2-nistp384,ecdsa-sha2-nistp521,rsa-sha2-512,rsa-sha2-256,ssh-dss,"
                                         "sk-ssh-ed25519@openssh.com,sk-ecdsa-sha2-nistp256@openssh.com";
  // DSA keys from every container, and keys from the formats that were not read before.
  static const struct { const char* key; const char* algorithm; } kKinds[] = {
      {"dsa openssh", "ssh-dss"},          {"dsa pem", "ssh-dss"},                      {"dsa pkcs8", "ssh-dss"},          {"ppk3 dsa encrypted", "ssh-dss"},
      {"dsa legacy pem -aes256", "ssh-dss"}, {"rsa legacy pem -des3", "rsa-sha2-512"},  {"pkcs8 scrypt aes-128-cbc", "rsa-sha2-512"},
      {"ppk3 ed25519 encrypted", "ssh-ed25519"}, {"ppk2 p384", "ecdsa-sha2-nistp384"},  {"ed25519 3des-cbc", "ssh-ed25519"}};
  for (const auto& kind : kKinds) {
    SftpRig rig(a);
    fakessh::Bytes blob;
    SharedPointer<SshPrivateKey> key = vector_key(kind.key, a, &blob);
    rig.store->keys.push_back(blob);
    rig.store->sig_algs = kEverything;
    rig.store->password.clear();
    rig.fs.set_credentials("sftp.test", "alice", "");
    rig.fs.set_identity("sftp.test", key);
    const Status s = rig.touch();
    if (s != Status::Ok) printf("publickey with \"%s\": %s\n", kind.key, filesystem::status_name(s));
    CHECK(s == Status::Ok && rig.store->happened(std::string("publickey-signed ") + kind.algorithm + " ok") && rig.store->count("publickey-signed") == 1);
  }
  // Certificates: the server knows the authority, not the key.
  static const struct { const char* cert; const char* algorithm; } kCerts[] = {
      {"ed25519 by ed25519 CA", "ssh-ed25519-cert-v01@openssh.com"},       {"rsa2048 by ed25519 CA", "rsa-sha2-512-cert-v01@openssh.com"},
      {"p256 by ed25519 CA", "ecdsa-sha2-nistp256-cert-v01@openssh.com"},  {"p521 by ed25519 CA", "ecdsa-sha2-nistp521-cert-v01@openssh.com"},
      {"dsa by ed25519 CA", "ssh-dss-cert-v01@openssh.com"},               {"ed25519 by rsa CA (rsa-sha2-256)", "ssh-ed25519-cert-v01@openssh.com"},
      {"rsa by ecdsa CA", "rsa-sha2-512-cert-v01@openssh.com"},            {"ed25519 by the cryptography package", "ssh-ed25519-cert-v01@openssh.com"}};
  for (const auto& c : kCerts) {
    const SshCertVector* v = find_cert_vector(c.cert);
    if (!v) continue;
    SftpRig rig(a);
    SharedPointer<SshPrivateKey> key = vector_key(v->key, a, nullptr);
    CHECK(key && key->set_certificate(ConstByteView(reinterpret_cast<const uint8_t*>(v->file), v->file_size)) == Status::Ok);
    rig.store->cert_authorities.push_back(fakessh::Bytes(v->authority, v->authority + v->authority_size));
    rig.store->sig_algs = kEverything;
    rig.store->password.clear();
    rig.fs.set_credentials("sftp.test", "alice", "");
    rig.fs.set_identity("sftp.test", key);
    const Status s = rig.touch();
    if (s != Status::Ok) printf("certificate login \"%s\": %s\n", c.cert, filesystem::status_name(s));
    CHECK(s == Status::Ok && rig.fs.login_detail("sftp.test") == SshLoginDetail::Success);
    CHECK(rig.store->happened(std::string("publickey-query ") + c.algorithm) && rig.store->happened(std::string("publickey-signed ") + c.algorithm + " ok"));
    CHECK(rig.store->happened("login publickey") && rig.store->count("publickey-signed") == 1 && rig.store->count("certificate refused") == 0);
  }
  {   // an RSA certificate at a server that says nothing about its algorithms, and at one that has SHA-1 only
    const SshCertVector* v = find_cert_vector("rsa2048 by ed25519 CA");
    for (int old = 0; v && old < 2; ++old) {
      SftpRig rig(a);
      SharedPointer<SshPrivateKey> key = vector_key(v->key, a, nullptr);
      CHECK(key && key->set_certificate(ConstByteView(reinterpret_cast<const uint8_t*>(v->file), v->file_size)) == Status::Ok);
      rig.store->cert_authorities.push_back(fakessh::Bytes(v->authority, v->authority + v->authority_size));
      rig.store->ext_info = false;
      rig.store->sig_algs = old ? "ssh-rsa" : "rsa-sha2-256";
      rig.store->password.clear();
      rig.fs.set_credentials("sftp.test", "alice", "");
      rig.fs.set_identity("sftp.test", key);
      CHECK(rig.touch() == Status::Ok && rig.store->happened("publickey-query rsa-sha2-256-cert-v01@openssh.com"));
      CHECK(rig.store->happened(old ? "publickey-signed ssh-rsa-cert-v01@openssh.com ok" : "publickey-signed rsa-sha2-256-cert-v01@openssh.com ok"));
    }
  }
  // What a server turns a certificate down for: an authority it does not trust, another user's certificate, one that has run out, one
  // that is not valid yet. The password is next each time.
  static const struct { const char* cert; const char* why; } kRefused[] = {
      {"ed25519 by ed25519 CA", "authority"}, {"p256 by dsa CA", "principal"}, {"rsa by ecdsa CA", "expired"}, {"ed25519 by ed25519 CA", "early"}};
  for (const auto& c : kRefused) {
    const SshCertVector* v = find_cert_vector(c.cert);
    if (!v) continue;
    SftpRig rig(a);
    SharedPointer<SshPrivateKey> key = vector_key(v->key, a, nullptr);
    CHECK(key && key->set_certificate(ConstByteView(reinterpret_cast<const uint8_t*>(v->file), v->file_size)) == Status::Ok);
    const std::string why = c.why;
    const SshCertVector* other = find_cert_vector("rsa by ecdsa CA");
    const SshCertVector* trusted = why == "authority" ? other : v;
    rig.store->cert_authorities.push_back(fakessh::Bytes(trusted->authority, trusted->authority + trusted->authority_size));
    if (why == "expired") rig.store->now = v->valid_before;
    if (why == "early") rig.store->now = v->valid_after - 1;
    rig.store->sig_algs = kEverything;
    rig.fs.set_credentials("sftp.test", "alice", "secret");
    rig.fs.set_identity("sftp.test", key);
    const Status s = rig.touch();
    if (s != Status::Ok) printf("refused certificate (%s): %s\n", c.why, filesystem::status_name(s));
    CHECK(s == Status::Ok && rig.store->happened("login password") && rig.store->count("publickey-signed") == 0);
    CHECK(rig.store->count("publickey-query") == (key->kind() == SshPrivateKey::Kind::Rsa ? 2 : 1));
    // The same certificate with what was wrong put right.
    SftpRig good(a);
    good.store->cert_authorities.push_back(fakessh::Bytes(v->authority, v->authority + v->authority_size));
    good.store->sig_algs = kEverything;
    good.store->user = why == "principal" ? "bob" : "alice";
    good.store->now = why == "expired" ? v->valid_before - 1 : why == "early" ? v->valid_after : good.store->now;
    good.store->password.clear();
    good.fs.set_credentials("sftp.test", why == "principal" ? "bob" : "alice", "");
    good.fs.set_identity("sftp.test", key);
    CHECK(good.touch() == Status::Ok && good.store->happened("login publickey"));
  }
  // Security keys: the authenticator signs, behind CTAPHID.
  static const struct { const char* key; const char* cert; const char* algorithm; } kSecurityKeys[] = {
      {"sk-ed25519 openssh", nullptr, "sk-ssh-ed25519@openssh.com"},
      {"sk-ecdsa openssh chacha20", nullptr, "sk-ecdsa-sha2-nistp256@openssh.com"},
      {"sk-ed25519 openssh", "sk-ed25519 by ed25519 CA", "sk-ssh-ed25519-cert-v01@openssh.com"},
      {"sk-ecdsa openssh", "sk-ecdsa by ed25519 CA", "sk-ecdsa-sha2-nistp256-cert-v01@openssh.com"}};
  for (const auto& k : kSecurityKeys) {
    softkey::HidTransport usb(g_authenticator);
    CtapHidDevice device(a, usb, 21);
    SftpRig rig(a);
    fakessh::Bytes blob;
    SharedPointer<SshPrivateKey> key = vector_key(k.key, a, &blob);
    if (!key) continue;
    key->set_security_key_device(&device);
    if (k.cert) {
      const SshCertVector* v = find_cert_vector(k.cert);
      CHECK(v && key->set_certificate(ConstByteView(reinterpret_cast<const uint8_t*>(v->file), v->file_size)) == Status::Ok);
      if (v) rig.store->cert_authorities.push_back(fakessh::Bytes(v->authority, v->authority + v->authority_size));
    } else {
      rig.store->keys.push_back(blob);
    }
    rig.store->sig_algs = kEverything;
    rig.store->password.clear();
    rig.fs.set_credentials("sftp.test", "alice", "");
    rig.fs.set_identity("sftp.test", key);
    g_authenticator.touch_after = 2;
    const Status s = rig.touch();
    if (s != Status::Ok) printf("security key login \"%s\": %s\n", k.algorithm, filesystem::status_name(s));
    CHECK(s == Status::Ok && rig.store->happened(std::string("publickey-signed ") + k.algorithm + " ok") && usb.requests == 1);
    g_authenticator.touch_after = 0;
  }
  {   // no authenticator: the key cannot log in (and the password does)
    SftpRig rig(a);
    fakessh::Bytes blob;
    SharedPointer<SshPrivateKey> key = vector_key("sk-ed25519 openssh", a, &blob);
    rig.store->keys.push_back(blob);
    rig.store->sig_algs = kEverything;
    rig.fs.set_credentials("sftp.test", "alice", "secret");
    rig.fs.set_identity("sftp.test", key);
    CHECK(rig.touch() == Status::Ok && rig.store->happened("publickey-query sk-ssh-ed25519@openssh.com") && rig.store->count("publickey-signed") == 0);
    CHECK(rig.store->happened("login password"));
    // ... and with nothing else to offer, the login does not happen.
    rig.fs.set_credentials("sftp.test", "alice", "");
    CHECK(rig.touch() != Status::Ok && rig.store->count("publickey-signed") == 0);
  }
  CHECK(a.live == 0);
}

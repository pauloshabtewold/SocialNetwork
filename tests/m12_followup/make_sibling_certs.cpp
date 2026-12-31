// graphstore_make_sibling_certs: writes the certificates of the TLS address
// check test.
//
//   graphstore_make_sibling_certs <dir>
//
// Writes into <dir>: ca.pem (a self-signed CA), right-ip.pem and
// right-ip.key (a server certificate signed by that CA with subjectAltName
// IP 127.0.0.1) and wrong-ip.pem and wrong-ip.key (a server certificate
// signed by the same CA with subjectAltName IP 10.0.0.1). Keys are EC P-256,
// mode 0600. tests/m12_auth/make_test_certs.cpp does not write its CA key, so
// a sibling certificate of its CA cannot be made from its output. Prints
// nothing on success and never prints key or certificate bytes; exits 1
// naming the step that failed, 2 on usage.

#include <cstdio>
#include <iostream>
#include <memory>
#include <string>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

namespace {

struct KeyFree {
    void operator()(EVP_PKEY* key) const { EVP_PKEY_free(key); }
};
struct CertFree {
    void operator()(X509* cert) const { X509_free(cert); }
};
using Key = std::unique_ptr<EVP_PKEY, KeyFree>;
using Cert = std::unique_ptr<X509, CertFree>;

int fail(const std::string& step) {
    std::cerr << "graphstore_make_sibling_certs: " << step << " failed\n";
    return 1;
}

Key newKey() {
    return Key(EVP_PKEY_Q_keygen(nullptr, nullptr, "EC", "P-256"));
}

// post: ext added to cert, made in the context of issuer and cert
bool addExt(X509* cert, X509* issuer, int nid, const char* value) {
    X509V3_CTX ctx;
    X509V3_set_ctx_nodb(&ctx);
    X509V3_set_ctx(&ctx, issuer, cert, nullptr, nullptr, 0);
    X509_EXTENSION* ext = X509V3_EXT_conf_nid(nullptr, &ctx, nid, value);
    if (ext == nullptr) {
        return false;
    }
    const bool added = X509_add_ext(cert, ext, -1) == 1;
    X509_EXTENSION_free(ext);
    return added;
}

// post: a certificate for key with common name cn, signed by issuerKey under
//       issuer's subject (a self-signed CA when issuer is null, else a server
//       certificate whose subjectAltName is san)
Cert makeCert(EVP_PKEY* key, const char* cn, long serial, X509* issuer, EVP_PKEY* issuerKey,
              const char* san) {
    Cert cert(X509_new());
    if (!cert || X509_set_version(cert.get(), 2) != 1 ||
        ASN1_INTEGER_set(X509_get_serialNumber(cert.get()), serial) != 1 ||
        X509_gmtime_adj(X509_getm_notBefore(cert.get()), -3600) == nullptr ||
        X509_gmtime_adj(X509_getm_notAfter(cert.get()), 30L * 24 * 3600) == nullptr ||
        X509_set_pubkey(cert.get(), key) != 1) {
        return nullptr;
    }
    // OpenSSL 4 returns the subject as const, so the name is built apart and
    // set, which OpenSSL 3 takes too.
    X509_NAME* name = X509_NAME_new();
    const bool named =
        name != nullptr &&
        X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
                                   reinterpret_cast<const unsigned char*>(cn), -1, -1, 0) == 1 &&
        X509_set_subject_name(cert.get(), name) == 1;
    X509_NAME_free(name);
    if (!named) {
        return nullptr;
    }
    X509* signer = issuer != nullptr ? issuer : cert.get();
    if (X509_set_issuer_name(cert.get(), X509_get_subject_name(signer)) != 1) {
        return nullptr;
    }
    bool ok = addExt(cert.get(), signer, NID_subject_key_identifier, "hash");
    if (issuer == nullptr) {
        ok = ok && addExt(cert.get(), signer, NID_basic_constraints, "critical,CA:TRUE") &&
             addExt(cert.get(), signer, NID_key_usage, "critical,keyCertSign,cRLSign");
    } else {
        ok = ok && addExt(cert.get(), signer, NID_authority_key_identifier, "keyid") &&
             addExt(cert.get(), signer, NID_basic_constraints, "critical,CA:FALSE") &&
             addExt(cert.get(), signer, NID_key_usage, "critical,digitalSignature") &&
             addExt(cert.get(), signer, NID_ext_key_usage, "serverAuth") &&
             addExt(cert.get(), signer, NID_subject_alt_name, san);
    }
    if (!ok || X509_sign(cert.get(), issuerKey, EVP_sha256()) == 0) {
        return nullptr;
    }
    return cert;
}

bool writeCert(const std::string& path, X509* cert) {
    std::FILE* file = std::fopen(path.c_str(), "w");
    if (file == nullptr) {
        return false;
    }
    const bool written = PEM_write_X509(file, cert) == 1;
    return std::fclose(file) == 0 && written;
}

// post: key written to path as PEM with mode 0600
bool writeKey(const std::string& path, EVP_PKEY* key) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
    if (fd < 0) {
        return false;
    }
    if (::fchmod(fd, 0600) != 0) {
        ::close(fd);
        return false;
    }
    std::FILE* file = ::fdopen(fd, "w");
    if (file == nullptr) {
        ::close(fd);
        return false;
    }
    const bool written =
        PEM_write_PrivateKey(file, key, nullptr, nullptr, 0, nullptr, nullptr) == 1;
    return std::fclose(file) == 0 && written;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: graphstore_make_sibling_certs <dir>\n";
        return 2;
    }
    const std::string dir = argv[1];

    const Key caKey = newKey();
    const Key rightKey = newKey();
    const Key wrongKey = newKey();
    if (!caKey || !rightKey || !wrongKey) {
        return fail("EVP_PKEY_Q_keygen");
    }
    const Cert ca =
        makeCert(caKey.get(), "graphstore sibling test CA", 1, nullptr, caKey.get(), nullptr);
    if (!ca) {
        return fail("CA certificate");
    }
    const Cert right =
        makeCert(rightKey.get(), "127.0.0.1", 2, ca.get(), caKey.get(), "IP:127.0.0.1");
    if (!right) {
        return fail("right-ip certificate");
    }
    const Cert wrong = makeCert(wrongKey.get(), "10.0.0.1", 3, ca.get(), caKey.get(), "IP:10.0.0.1");
    if (!wrong) {
        return fail("wrong-ip certificate");
    }
    if (!writeCert(dir + "/ca.pem", ca.get())) {
        return fail("write ca.pem");
    }
    if (!writeCert(dir + "/right-ip.pem", right.get()) ||
        !writeKey(dir + "/right-ip.key", rightKey.get())) {
        return fail("write right-ip.pem or right-ip.key");
    }
    if (!writeCert(dir + "/wrong-ip.pem", wrong.get()) ||
        !writeKey(dir + "/wrong-ip.key", wrongKey.get())) {
        return fail("write wrong-ip.pem or wrong-ip.key");
    }
    return 0;
}

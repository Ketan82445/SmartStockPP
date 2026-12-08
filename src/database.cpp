#include "smartstock.hpp"

#include <sqlite3.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <random>
#include <sstream>

namespace smartstock {
namespace {

// Self-contained SHA-256 + HMAC-SHA256 + PBKDF2-HMAC-SHA256 (zero external crypto dependencies).
using Digest = std::array<std::uint8_t, 32>;

constexpr std::uint32_t rotr(std::uint32_t x, std::uint32_t n) {
    return (x >> n) | (x << (32 - n));
}

Digest sha256Bytes(const std::vector<std::uint8_t>& input) {
    static constexpr std::array<std::uint32_t, 64> k = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
    };

    std::array<std::uint32_t, 8> h = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };

    std::vector<std::uint8_t> padded = input;
    const std::uint64_t bitLen = static_cast<std::uint64_t>(input.size()) * 8ULL;
    padded.push_back(0x80u);
    while (padded.size() % 64 != 56) padded.push_back(0x00u);
    for (int shift = 56; shift >= 0; shift -= 8) {
        padded.push_back(static_cast<std::uint8_t>((bitLen >> shift) & 0xFFu));
    }

    for (size_t chunk = 0; chunk < padded.size(); chunk += 64) {
        std::array<std::uint32_t, 64> w{};
        for (size_t i = 0; i < 16; ++i) {
            const size_t idx = chunk + i * 4;
            w[i] = (static_cast<std::uint32_t>(padded[idx]) << 24) |
                   (static_cast<std::uint32_t>(padded[idx + 1]) << 16) |
                   (static_cast<std::uint32_t>(padded[idx + 2]) << 8) |
                   static_cast<std::uint32_t>(padded[idx + 3]);
        }
        for (size_t i = 16; i < 64; ++i) {
            const std::uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const std::uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }

        auto [a, b, c, d, e, f, g, hh] = h;
        for (size_t i = 0; i < 64; ++i) {
            const std::uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const std::uint32_t ch = (e & f) ^ ((~e) & g);
            const std::uint32_t temp1 = hh + S1 + ch + k[i] + w[i];
            const std::uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t temp2 = S0 + maj;

            hh = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }

        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
        h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }

    Digest out{};
    for (size_t i = 0; i < 8; ++i) {
        out[i * 4] = static_cast<std::uint8_t>((h[i] >> 24) & 0xFFu);
        out[i * 4 + 1] = static_cast<std::uint8_t>((h[i] >> 16) & 0xFFu);
        out[i * 4 + 2] = static_cast<std::uint8_t>((h[i] >> 8) & 0xFFu);
        out[i * 4 + 3] = static_cast<std::uint8_t>(h[i] & 0xFFu);
    }
    return out;
}

Digest hmacSha256(const std::vector<std::uint8_t>& key, const std::vector<std::uint8_t>& message) {
    std::array<std::uint8_t, 64> blockKey{};
    if (key.size() > 64) {
        const Digest hashed = sha256Bytes(key);
        std::copy(hashed.begin(), hashed.end(), blockKey.begin());
    } else {
        std::copy(key.begin(), key.end(), blockKey.begin());
    }

    std::vector<std::uint8_t> inner(64 + message.size());
    std::vector<std::uint8_t> outer(64 + 32);
    for (size_t i = 0; i < 64; ++i) {
        inner[i] = static_cast<std::uint8_t>(blockKey[i] ^ 0x36u);
        outer[i] = static_cast<std::uint8_t>(blockKey[i] ^ 0x5cu);
    }
    std::copy(message.begin(), message.end(), inner.begin() + 64);

    const Digest innerHash = sha256Bytes(inner);
    std::copy(innerHash.begin(), innerHash.end(), outer.begin() + 64);
    return sha256Bytes(outer);
}

Digest pbkdf2Sha256(const std::string& password, const std::vector<std::uint8_t>& salt, int iterations) {
    const std::vector<std::uint8_t> pwdBytes(password.begin(), password.end());
    std::vector<std::uint8_t> blockInput = salt;
    blockInput.push_back(0);
    blockInput.push_back(0);
    blockInput.push_back(0);
    blockInput.push_back(1);

    Digest u = hmacSha256(pwdBytes, blockInput);
    Digest dk = u;
    for (int iter = 1; iter < iterations; ++iter) {
        u = hmacSha256(pwdBytes, std::vector<std::uint8_t>(u.begin(), u.end()));
        for (size_t i = 0; i < dk.size(); ++i) dk[i] ^= u[i];
    }
    return dk;
}

std::string toHex(const std::uint8_t* data, size_t len) {
    static constexpr char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out.push_back(hex[(data[i] >> 4) & 0x0Fu]);
        out.push_back(hex[data[i] & 0x0Fu]);
    }
    return out;
}

bool fromHex(const std::string& hex, std::vector<std::uint8_t>& out) {
    if (hex.size() % 2 != 0) return false;
    out.clear();
    out.reserve(hex.size() / 2);
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < hex.size(); i += 2) {
        const int hi = nibble(hex[i]);
        const int lo = nibble(hex[i + 1]);
        if (hi < 0 || lo < 0) return false;
        out.push_back(static_cast<std::uint8_t>((hi << 4) | lo));
    }
    return true;
}

bool constantTimeEquals(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    unsigned int diff = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<unsigned int>(static_cast<unsigned char>(a[i]) ^
                                          static_cast<unsigned char>(b[i]));
    }
    return diff == 0;
}

std::string legacyFnv1a(const std::string& password) {
    std::uint64_t h = 1469598103934665603ULL;
    for (unsigned char c : password) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    std::ostringstream out;
    out << std::hex << h;
    return out.str();
}

constexpr int kPbkdf2Iterations = 10000;

} // namespace

// ---------------------------------------------------------------------------
// Statement
// ---------------------------------------------------------------------------
Statement::Statement(sqlite3* db, const std::string& sql) : db_(db) {
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &stmt_, nullptr) != SQLITE_OK) {
        throw DbError(std::string("SQL prepare failed: ") + sqlite3_errmsg(db_) + " | " + sql);
    }
}

Statement::~Statement() {
    if (stmt_) sqlite3_finalize(stmt_);
}

Statement::Statement(Statement&& other) noexcept : db_(other.db_), stmt_(other.stmt_) {
    other.db_ = nullptr;
    other.stmt_ = nullptr;
}

Statement& Statement::operator=(Statement&& other) noexcept {
    if (this != &other) {
        if (stmt_) sqlite3_finalize(stmt_);
        db_ = other.db_;
        stmt_ = other.stmt_;
        other.db_ = nullptr;
        other.stmt_ = nullptr;
    }
    return *this;
}

void Statement::bind(int index, int value) {
    if (sqlite3_bind_int(stmt_, index, value) != SQLITE_OK) throw DbError(sqlite3_errmsg(db_));
}

void Statement::bind(int index, long long value) {
    if (sqlite3_bind_int64(stmt_, index, value) != SQLITE_OK) throw DbError(sqlite3_errmsg(db_));
}

void Statement::bind(int index, double value) {
    if (sqlite3_bind_double(stmt_, index, value) != SQLITE_OK) throw DbError(sqlite3_errmsg(db_));
}

void Statement::bind(int index, const std::string& value) {
    if (sqlite3_bind_text(stmt_, index, value.c_str(), static_cast<int>(value.size()), SQLITE_TRANSIENT) != SQLITE_OK) {
        throw DbError(sqlite3_errmsg(db_));
    }
}

void Statement::bindNull(int index) {
    if (sqlite3_bind_null(stmt_, index) != SQLITE_OK) throw DbError(sqlite3_errmsg(db_));
}

bool Statement::step() {
    const int rc = sqlite3_step(stmt_);
    if (rc == SQLITE_ROW) return true;
    if (rc == SQLITE_DONE) return false;
    throw DbError(std::string("SQL step failed: ") + sqlite3_errmsg(db_));
}

void Statement::execute() {
    (void)step();
}

void Statement::reset() {
    sqlite3_reset(stmt_);
    sqlite3_clear_bindings(stmt_);
}

int Statement::integer(int column) const { return sqlite3_column_int(stmt_, column); }
long long Statement::integer64(int column) const { return sqlite3_column_int64(stmt_, column); }
double Statement::real(int column) const { return sqlite3_column_double(stmt_, column); }

std::string Statement::text(int column) const {
    const auto* v = sqlite3_column_text(stmt_, column);
    return v ? reinterpret_cast<const char*>(v) : std::string{};
}

bool Statement::isNull(int column) const {
    return sqlite3_column_type(stmt_, column) == SQLITE_NULL;
}

// ---------------------------------------------------------------------------
// Database & Transaction
// ---------------------------------------------------------------------------
Database::Database(const std::string& path) : path_(path) {
    if (sqlite3_open(path.c_str(), &db_) != SQLITE_OK) {
        std::string err = db_ ? sqlite3_errmsg(db_) : "unable to allocate SQLite connection";
        if (db_) sqlite3_close(db_);
        db_ = nullptr;
        throw DbError("Cannot open database: " + err);
    }
    sqlite3_busy_timeout(db_, 5000);
    exec("PRAGMA foreign_keys = ON;");
    exec("PRAGMA journal_mode = WAL;");
}

Database::~Database() {
    if (db_) sqlite3_close(db_);
}

void Database::exec(const std::string& sql) const {
    char* error = nullptr;
    const int rc = sqlite3_exec(db_, sql.c_str(), nullptr, nullptr, &error);
    if (rc != SQLITE_OK) {
        std::string message = error ? error : sqlite3_errmsg(db_);
        sqlite3_free(error);
        throw DbError("SQL execution failed: " + message);
    }
}

long long Database::lastInsertId() const { return sqlite3_last_insert_rowid(db_); }
int Database::changes() const { return sqlite3_changes(db_); }

void Database::migrateSchemaIfNeeded() {
    int version = 0;
    {
        Statement q(db_, "PRAGMA user_version;");
        if (q.step()) version = q.integer(0);
    }
    if (version >= 1) return;

    bool hasLegacySalesHistory = false;
    {
        Statement q(db_, "SELECT COUNT(*) FROM sqlite_master WHERE type='table' AND name='sales_history';");
        if (q.step() && q.integer(0) > 0) hasLegacySalesHistory = true;
    }

    if (hasLegacySalesHistory) {
        if (!path_.empty() && path_ != ":memory:" && std::filesystem::exists(path_)) {
            std::filesystem::copy_file(path_, path_ + ".bak",
                                       std::filesystem::copy_options::overwrite_existing);
        }
        bool hasUnitPrice = false;
        {
            Statement cols(db_, "PRAGMA table_info(sales_history);");
            while (cols.step()) {
                if (cols.text(1) == "unit_price") {
                    hasUnitPrice = true;
                    break;
                }
            }
        }
        Transaction tx(*this);
        if (!hasUnitPrice) {
            exec("ALTER TABLE sales_history ADD COLUMN unit_price REAL NOT NULL DEFAULT 0 CHECK(unit_price >= 0);");
        }
        exec("CREATE UNIQUE INDEX IF NOT EXISTS idx_one_active_cart ON carts(customer_id) WHERE status = 'ACTIVE';");
        tx.commit();
    }

    exec("PRAGMA user_version = 1;");
}

void Database::initializeSchema(const std::string& schemaPath) {
    std::filesystem::path resolved(schemaPath);
    if (!std::filesystem::exists(resolved)) {
        const std::filesystem::path candidates[] = {
            std::filesystem::path("..") / schemaPath,
            std::filesystem::path("../..") / schemaPath,
#ifdef SMARTSTOCK_SOURCE_DIR
            std::filesystem::path(SMARTSTOCK_SOURCE_DIR) / schemaPath,
#endif
        };
        for (const auto& candidate : candidates) {
            if (std::filesystem::exists(candidate)) {
                resolved = candidate;
                break;
            }
        }
    }
    std::ifstream file(resolved);
    if (!file) {
        throw DbError("Could not read schema file: " + resolved.string() +
                      ". Run from the project folder or rebuild with CMake.");
    }
    std::ostringstream buffer;
    buffer << file.rdbuf();

    // Migrate older v0 databases safely before running CREATE TABLE/INDEX IF NOT EXISTS.
    migrateSchemaIfNeeded();
    exec(buffer.str());
}

Transaction::Transaction(Database& db) : db_(db) {
    if (db_.inTransaction()) throw DbError("Nested transaction is not supported.");
    db_.exec("BEGIN IMMEDIATE TRANSACTION;");
    db_.setInTransaction(true);
}

Transaction::~Transaction() {
    if (active_) {
        try {
            rollback();
        } catch (...) {
        }
    }
}

void Transaction::commit() {
    if (active_) {
        db_.exec("COMMIT;");
        db_.setInTransaction(false);
        active_ = false;
    }
}

void Transaction::rollback() {
    if (active_) {
        db_.exec("ROLLBACK;");
        db_.setInTransaction(false);
        active_ = false;
    }
}

// ---------------------------------------------------------------------------
// Utility & Security Helpers
// ---------------------------------------------------------------------------
std::string hashPassword(const std::string& password) {
    std::random_device rd;
    std::vector<std::uint8_t> salt(16);
    for (size_t i = 0; i < salt.size(); i += 4) {
        const std::uint32_t r = static_cast<std::uint32_t>(rd());
        salt[i] = static_cast<std::uint8_t>((r >> 24) & 0xFFu);
        salt[i + 1] = static_cast<std::uint8_t>((r >> 16) & 0xFFu);
        salt[i + 2] = static_cast<std::uint8_t>((r >> 8) & 0xFFu);
        salt[i + 3] = static_cast<std::uint8_t>(r & 0xFFu);
    }
    const Digest dk = pbkdf2Sha256(password, salt, kPbkdf2Iterations);
    return "pbkdf2$" + toHex(salt.data(), salt.size()) + "$" + toHex(dk.data(), dk.size());
}

bool isLegacyPasswordHash(const std::string& storedHash) {
    return storedHash.rfind("pbkdf2$", 0) != 0;
}

bool verifyPassword(const std::string& password, const std::string& storedHash) {
    if (isLegacyPasswordHash(storedHash)) {
        return constantTimeEquals(legacyFnv1a(password), storedHash);
    }
    const size_t first = storedHash.find('$');
    const size_t second = storedHash.find('$', first + 1);
    if (first == std::string::npos || second == std::string::npos) return false;

    const std::string saltHex = storedHash.substr(first + 1, second - first - 1);
    const std::string digestHex = storedHash.substr(second + 1);
    std::vector<std::uint8_t> salt;
    if (!fromHex(saltHex, salt) || salt.empty()) return false;

    const Digest expected = pbkdf2Sha256(password, salt, kPbkdf2Iterations);
    return constantTimeEquals(toHex(expected.data(), expected.size()), digestHex);
}

std::string dateDaysAgo(int days) {
    const auto todayUtc = std::chrono::floor<std::chrono::days>(std::chrono::system_clock::now());
    const std::chrono::year_month_day ymd{todayUtc - std::chrono::days{days}};
    std::ostringstream out;
    out << std::setfill('0')
        << std::setw(4) << static_cast<int>(ymd.year()) << '-'
        << std::setw(2) << static_cast<unsigned>(ymd.month()) << '-'
        << std::setw(2) << static_cast<unsigned>(ymd.day());
    return out.str();
}

std::string money(double value) {
    std::ostringstream out;
    out << "Rs " << std::fixed << std::setprecision(2) << value;
    return out.str();
}

std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return value;
}

std::string trim(const std::string& value) {
    const size_t first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    const size_t last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

std::string csvEscape(const std::string& value) {
    std::string cleaned;
    cleaned.reserve(value.size());
    for (char c : value) {
        cleaned.push_back((c == '\r' || c == '\n') ? ' ' : c);
    }
    if (!cleaned.empty()) {
        const char first = cleaned.front();
        if (first == '=' || first == '+' || first == '-' || first == '@' || first == '\t') {
            cleaned.insert(cleaned.begin(), '\'');
        }
    }
    std::string out = "\"";
    for (char c : cleaned) {
        if (c == '"') out += "\"\"";
        else out.push_back(c);
    }
    out.push_back('"');
    return out;
}

// ---------------------------------------------------------------------------
// Demo Seeding (Single Atomic Transaction)
// ---------------------------------------------------------------------------
void Database::seedDemoData() {
    int userCount = 0;
    int productCount = 0;
    {
        Statement q(db_, "SELECT (SELECT COUNT(*) FROM users), (SELECT COUNT(*) FROM products);");
        if (q.step()) {
            userCount = q.integer(0);
            productCount = q.integer(1);
        }
    }
    if (userCount > 0 || productCount > 0) return;

    Transaction tx(*this);

    exec("INSERT INTO categories(name, description) VALUES "
         "('Electronics', 'Electronics and connected devices'),"
         "('Accessories', 'Computer and mobile accessories'),"
         "('Computing', 'Computers and peripherals');");

    exec("INSERT INTO warehouses(name, city, latitude, longitude, capacity) VALUES "
         "('Pune Central', 'Pune', 18.5204, 73.8567, 5000),"
         "('Mumbai Hub', 'Mumbai', 19.0760, 72.8777, 7000),"
         "('Nashik Depot', 'Nashik', 19.9975, 73.7898, 3000),"
         "('Surat Hub', 'Surat', 21.1702, 72.8311, 3500);");

    exec("INSERT INTO suppliers(name, contact, rating, reliability_score) VALUES "
         "('Apex Wholesale', 'apex@example.local', 4.2, 70),"
         "('Swift Supply Co', 'swift@example.local', 4.7, 91),"
         "('Value Source', 'value@example.local', 3.8, 60);");

    exec("INSERT INTO products(name, description, category_id, price) VALUES "
         "('Wireless Mouse', '2.4GHz wireless mouse', 2, 799),"
         "('Mechanical Keyboard', 'Compact mechanical keyboard', 2, 2499),"
         "('HD Webcam', '1080p USB webcam', 1, 3299),"
         "('Bluetooth Speaker', 'Portable Bluetooth speaker', 1, 1999),"
         "('Office Laptop', '14-inch work laptop', 3, 54999),"
         "('USB-C Hub', '7-in-1 USB-C hub', 2, 1899);");

    // Seed initial stock: Mouse is low to trigger reorder; Speaker has old sales to trigger dead-stock.
    exec("INSERT INTO inventory(product_id, warehouse_id, quantity, reserved_quantity, reorder_point, safety_stock) VALUES "
         "(1, 1, 5, 0, 38, 10), (1, 2, 2, 0, 38, 10), (1, 3, 1, 0, 38, 10),"
         "(2, 1, 50, 0, 25, 8), (2, 2, 24, 0, 25, 8), (2, 3, 10, 0, 25, 8),"
         "(3, 1, 6, 0, 25, 6), (3, 2, 15, 0, 25, 6), (3, 3, 5, 0, 25, 6),"
         "(4, 1, 70, 0, 20, 5), (4, 2, 55, 0, 20, 5), (4, 3, 35, 0, 20, 5),"
         "(5, 1, 8, 0, 12, 3), (5, 2, 14, 0, 12, 3), (5, 4, 5, 0, 12, 3),"
         "(6, 1, 32, 0, 15, 5), (6, 2, 18, 0, 15, 5), (6, 3, 12, 0, 15, 5);");

    exec("INSERT INTO supplier_products(supplier_id, product_id, unit_price, minimum_order_quantity, lead_time_days) VALUES "
         "(1, 1, 560, 10, 6), (2, 1, 585, 5, 3), (3, 1, 530, 20, 8),"
         "(1, 2, 1780, 5, 6), (2, 2, 1840, 3, 3), (3, 2, 1700, 10, 8),"
         "(1, 3, 2400, 5, 6), (2, 3, 2475, 3, 3), (3, 3, 2280, 10, 8),"
         "(1, 4, 1250, 10, 6), (2, 4, 1320, 5, 3), (3, 4, 1190, 20, 8),"
         "(1, 5, 45000, 2, 7), (2, 5, 46200, 1, 3), (3, 5, 43800, 3, 9),"
         "(1, 6, 1200, 10, 5), (2, 6, 1260, 5, 2), (3, 6, 1140, 15, 7);");

    exec("INSERT INTO warehouse_routes(from_warehouse_id, to_warehouse_id, distance_km, shipping_cost, travel_hours) VALUES "
         "(1, 2, 150, 220, 4), (2, 1, 150, 220, 4),"
         "(1, 3, 210, 260, 5), (3, 1, 210, 260, 5),"
         "(2, 3, 170, 245, 4.5), (3, 2, 170, 245, 4.5),"
         "(2, 4, 285, 360, 6), (4, 2, 285, 360, 6),"
         "(3, 4, 300, 380, 6.5), (4, 3, 300, 380, 6.5),"
         "(1, 4, 420, 500, 8), (4, 1, 420, 500, 8);");

    Statement users(db_, "INSERT INTO users(name, email, password_hash, role, supplier_id) VALUES (?, ?, ?, ?, ?);");
    auto addUser = [&](const std::string& name, const std::string& email,
                       const std::string& password, const std::string& role, int supplierId) {
        users.bind(1, name);
        users.bind(2, email);
        users.bind(3, hashPassword(password));
        users.bind(4, role);
        if (supplierId > 0) users.bind(5, supplierId);
        else users.bindNull(5);
        users.execute();
        users.reset();
    };
    addUser("System Administrator", "admin@smartstock.local", "admin123", "ADMIN", 0);
    addUser("Demo Customer", "customer@smartstock.local", "customer123", "CUSTOMER", 0);

    Statement supplierRows(db_, "SELECT supplier_id, name FROM suppliers ORDER BY supplier_id;");
    while (supplierRows.step()) {
        const int sid = supplierRows.integer(0);
        addUser(supplierRows.text(1), "supplier" + std::to_string(sid) + "@smartstock.local",
                "supplier123", "SUPPLIER", sid);
    }

    struct SeedProduct { int id; double price; };
    std::vector<SeedProduct> products;
    {
        Statement pq(db_, "SELECT product_id, price FROM products ORDER BY product_id;");
        while (pq.step()) products.push_back({pq.integer(0), pq.real(1)});
    }

    Statement sale(db_, "INSERT INTO sales_history(product_id, order_id, quantity, unit_price, sold_at) "
                        "VALUES (?, NULL, ?, ?, ?);");
    for (int day = 60; day >= 0; --day) {
        const std::string soldAt = dateDaysAgo(day) + " 12:00:00";
        for (size_t idx = 0; idx < products.size(); ++idx) {
            if (idx == 3 && day < 42) continue; // Bluetooth Speaker: no sales in last 41 days
            int qty = 0;
            if (idx == 0) qty = 4 + (day % 4);
            else if (idx == 1) qty = 2 + (day % 3);
            else if (idx == 2) qty = 1 + (day % 2);
            else if (idx == 3) qty = 1;
            else if (idx == 4) qty = (day % 6 == 0 ? 1 : 0);
            else qty = 2 + (day % 2);

            if (qty <= 0) continue;
            sale.bind(1, products[idx].id);
            sale.bind(2, qty);
            sale.bind(3, products[idx].price);
            sale.bind(4, soldAt);
            sale.execute();
            sale.reset();
        }
    }

    tx.commit();
}

} // namespace smartstock

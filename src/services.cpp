#include "smartstock.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <set>
#include <sstream>
#include <unordered_map>

namespace smartstock {
namespace {

bool isValidMovementType(const std::string& type) {
    return type == "PURCHASE" || type == "SALE" || type == "RETURN" ||
           type == "TRANSFER_IN" || type == "TRANSFER_OUT" ||
           type == "DAMAGE" || type == "ADJUSTMENT";
}

bool isValidOrderTransition(const std::string& fromStatus, const std::string& toStatus) {
    if (fromStatus == "PLACED") return toStatus == "CONFIRMED";
    if (fromStatus == "CONFIRMED") return toStatus == "PROCESSING" || toStatus == "SHIPPED";
    if (fromStatus == "PROCESSING") return toStatus == "SHIPPED" || toStatus == "DELIVERED";
    if (fromStatus == "SHIPPED") return toStatus == "DELIVERED";
    return false;
}

std::optional<std::chrono::sys_days> parseUtcDate(const std::string& ymd) {
    int year = 0;
    unsigned month = 0;
    unsigned day = 0;
    char dash1 = 0;
    char dash2 = 0;
    std::istringstream in(ymd);
    if (!(in >> year >> dash1 >> month >> dash2 >> day) || dash1 != '-' || dash2 != '-') {
        return std::nullopt;
    }
    const std::chrono::year_month_day parsed{
        std::chrono::year{year},
        std::chrono::month{month},
        std::chrono::day{day}
    };
    if (!parsed.ok()) return std::nullopt;
    return std::chrono::sys_days{parsed};
}

} // namespace

// ---------------------------------------------------------------------------
// NotificationService
// ---------------------------------------------------------------------------
void NotificationService::notify(const std::string& level, const std::string& message, int userId) {
    // Notifications are best-effort so a logging failure never hides a committed business action.
    try {
        Statement s(db_.handle(),
                    "INSERT INTO notifications(user_id, level, message) VALUES (?, ?, ?);");
        if (userId > 0) s.bind(1, userId);
        else s.bindNull(1);
        s.bind(2, level);
        s.bind(3, message);
        s.execute();
    } catch (const std::exception& e) {
        std::cerr << "Warning: could not persist notification: " << e.what() << "\n";
    }
}

void NotificationService::showRecent(const User& actor, int limit) const {
    const int safeLimit = std::max(1, limit);
    if (actor.role() == "ADMIN") {
        Statement s(db_.handle(),
                    "SELECT notification_id, level, message, created_at "
                    "FROM notifications ORDER BY notification_id DESC LIMIT ?;");
        s.bind(1, safeLimit);
        std::cout << "\nRecent notifications\n";
        bool any = false;
        while (s.step()) {
            any = true;
            std::cout << "#" << s.integer(0) << " [" << s.text(1) << "] "
                      << s.text(2) << " (" << s.text(3) << ")\n";
        }
        if (!any) std::cout << "No notifications yet.\n";
        return;
    }

    Statement s(db_.handle(),
                "SELECT notification_id, level, message, created_at "
                "FROM notifications WHERE user_id = ? OR user_id IS NULL "
                "ORDER BY notification_id DESC LIMIT ?;");
    s.bind(1, actor.id());
    s.bind(2, safeLimit);
    std::cout << "\nYour notifications\n";
    bool any = false;
    while (s.step()) {
        any = true;
        std::cout << "#" << s.integer(0) << " [" << s.text(1) << "] "
                  << s.text(2) << " (" << s.text(3) << ")\n";
    }
    if (!any) std::cout << "No notifications yet.\n";
}

// ---------------------------------------------------------------------------
// AuthService
// ---------------------------------------------------------------------------
int AuthService::registerCustomer(const std::string& rawName, const std::string& rawEmail,
                                  const std::string& password) {
    const std::string name = trim(rawName);
    const std::string email = trim(rawEmail);
    const size_t at = email.find('@');
    if (name.empty() || at == std::string::npos || at == 0 ||
        email.find(' ') != std::string::npos || password.size() < 6) {
        throw ValidationError("Enter a name, valid email, and password with at least 6 characters.");
    }

    {
        Statement exists(db_.handle(), "SELECT COUNT(*) FROM users WHERE email = ? COLLATE NOCASE;");
        exists.bind(1, email);
        if (exists.step() && exists.integer(0) > 0) {
            throw ValidationError("An account with that email already exists.");
        }
    }

    Statement s(db_.handle(),
                "INSERT INTO users(name, email, password_hash, role, supplier_id) "
                "VALUES (?, ?, ?, 'CUSTOMER', NULL);");
    s.bind(1, name);
    s.bind(2, email);
    s.bind(3, hashPassword(password));
    s.execute();
    return static_cast<int>(db_.lastInsertId());
}

std::unique_ptr<User> AuthService::login(const std::string& rawEmail, const std::string& password) {
    const std::string email = trim(rawEmail);
    Statement s(db_.handle(),
                "SELECT user_id, name, email, password_hash, role, COALESCE(supplier_id, 0) "
                "FROM users WHERE email = ? COLLATE NOCASE;");
    s.bind(1, email);
    if (!s.step()) return nullptr;

    const int id = s.integer(0);
    const std::string name = s.text(1);
    const std::string storedEmail = s.text(2);
    const std::string storedHash = s.text(3);
    const std::string role = s.text(4);
    const int supplierId = s.integer(5);

    if (!verifyPassword(password, storedHash)) return nullptr;

    // Transparently upgrade legacy hashes from pre-refactor databases to salted PBKDF2.
    if (isLegacyPasswordHash(storedHash)) {
        try {
            Statement up(db_.handle(), "UPDATE users SET password_hash = ? WHERE user_id = ?;");
            up.bind(1, hashPassword(password));
            up.bind(2, id);
            up.execute();
        } catch (...) {
        }
    }

    if (role == "ADMIN") return std::make_unique<Admin>(id, name, storedEmail);
    if (role == "CUSTOMER") return std::make_unique<Customer>(id, name, storedEmail);
    if (role == "SUPPLIER" && supplierId > 0) {
        return std::make_unique<SupplierUser>(id, name, storedEmail, supplierId);
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// ProductService
// ---------------------------------------------------------------------------
std::vector<Product> ProductService::list(const std::string& keyword, int categoryId,
                                          double minPrice, double maxPrice,
                                          const std::string& sortBy, bool onlyAvailable) const {
    if (!std::isfinite(minPrice) || !std::isfinite(maxPrice) || minPrice < 0.0 || maxPrice < minPrice) {
        throw ValidationError("Invalid price filter range.");
    }

    std::string order = "p.name COLLATE NOCASE";
    if (sortBy == "price") order = "p.price ASC, p.name COLLATE NOCASE";
    else if (sortBy == "price_desc") order = "p.price DESC, p.name COLLATE NOCASE";
    else if (sortBy == "rating") order = "rating DESC, p.name COLLATE NOCASE";
    else if (sortBy == "stock") order = "stock DESC, p.name COLLATE NOCASE";

    const std::string sql =
        "SELECT p.product_id, p.name, p.description, p.category_id, c.name, p.price, "
        "COALESCE((SELECT SUM(i.quantity - i.reserved_quantity) FROM inventory i WHERE i.product_id = p.product_id), 0) AS stock, "
        "COALESCE((SELECT AVG(r.rating) FROM reviews r WHERE r.product_id = p.product_id), 0) AS rating "
        "FROM products p JOIN categories c ON c.category_id = p.category_id "
        "WHERE p.active = 1 AND p.name LIKE ? AND (? = 0 OR p.category_id = ?) "
        "AND p.price BETWEEN ? AND ? "
        "AND (? = 0 OR COALESCE((SELECT SUM(i.quantity - i.reserved_quantity) FROM inventory i WHERE i.product_id = p.product_id), 0) > 0) "
        "ORDER BY " + order + ";";

    Statement s(db_.handle(), sql);
    s.bind(1, "%" + trim(keyword) + "%");
    s.bind(2, categoryId);
    s.bind(3, categoryId);
    s.bind(4, minPrice);
    s.bind(5, maxPrice);
    s.bind(6, onlyAvailable ? 1 : 0);

    std::vector<Product> out;
    while (s.step()) {
        out.push_back({s.integer(0), s.text(1), s.text(2), s.integer(3),
                       s.text(4), s.real(5), s.integer(6), s.real(7)});
    }
    return out;
}

Product ProductService::get(int productId) const {
    Statement s(db_.handle(),
                "SELECT p.product_id, p.name, p.description, p.category_id, c.name, p.price, "
                "COALESCE((SELECT SUM(quantity - reserved_quantity) FROM inventory WHERE product_id = p.product_id), 0), "
                "COALESCE((SELECT AVG(rating) FROM reviews WHERE product_id = p.product_id), 0) "
                "FROM products p JOIN categories c ON c.category_id = p.category_id "
                "WHERE p.product_id = ? AND p.active = 1;");
    s.bind(1, productId);
    if (!s.step()) throw ValidationError("Product not found or inactive.");
    return Product{s.integer(0), s.text(1), s.text(2), s.integer(3),
                   s.text(4), s.real(5), s.integer(6), s.real(7)};
}

int ProductService::add(const User& actor, const std::string& rawName, const std::string& description,
                        int categoryId, double price) {
    requireAdmin(actor);
    const std::string name = trim(rawName);
    if (name.empty() || !std::isfinite(price) || price < 0.0) {
        throw ValidationError("Product name is required and price must be finite and non-negative.");
    }
    {
        Statement cat(db_.handle(), "SELECT COUNT(*) FROM categories WHERE category_id = ?;");
        cat.bind(1, categoryId);
        if (!cat.step() || cat.integer(0) == 0) throw ValidationError("Unknown category.");
    }
    Statement s(db_.handle(),
                "INSERT INTO products(name, description, category_id, price) VALUES (?, ?, ?, ?);");
    s.bind(1, name);
    s.bind(2, trim(description));
    s.bind(3, categoryId);
    s.bind(4, price);
    s.execute();
    return static_cast<int>(db_.lastInsertId());
}

void ProductService::updatePrice(const User& actor, int productId, double price) {
    requireAdmin(actor);
    if (!std::isfinite(price) || price < 0.0) {
        throw ValidationError("Price must be finite and non-negative.");
    }
    Statement s(db_.handle(), "UPDATE products SET price = ? WHERE product_id = ? AND active = 1;");
    s.bind(1, price);
    s.bind(2, productId);
    s.execute();
    if (db_.changes() == 0) throw ValidationError("Product not found.");
}

std::vector<std::pair<int, std::string>> ProductService::categories() const {
    Statement s(db_.handle(), "SELECT category_id, name FROM categories ORDER BY name;");
    std::vector<std::pair<int, std::string>> out;
    while (s.step()) out.emplace_back(s.integer(0), s.text(1));
    return out;
}

std::vector<ReviewRecord> ProductService::reviews(int productId) const {
    Statement s(db_.handle(),
                "SELECT u.name, r.rating, r.review_text, r.created_at "
                "FROM reviews r JOIN users u ON u.user_id = r.customer_id "
                "WHERE r.product_id = ? ORDER BY r.created_at DESC;");
    s.bind(1, productId);
    std::vector<ReviewRecord> out;
    while (s.step()) out.push_back({s.text(0), s.integer(1), s.text(2), s.text(3)});
    return out;
}

void ProductService::showDetailsAndReviews(int productId) const {
    const Product p = get(productId);
    std::cout << "\n--- " << p.name << " (ID #" << p.id << ") ---\n"
              << "Category    : " << p.category << "\n"
              << "Price       : " << money(p.price) << "\n"
              << "Available   : " << p.stock << " units\n"
              << "Avg rating  : " << std::fixed << std::setprecision(1) << p.averageRating << "/5\n"
              << "Description : " << (p.description.empty() ? "-" : p.description) << "\n";

    const auto rows = reviews(productId);
    if (rows.empty()) {
        std::cout << "No customer reviews yet.\n";
        return;
    }
    std::cout << "\nVerified purchase reviews:\n";
    for (const auto& r : rows) {
        std::cout << "- " << r.customerName << " | " << r.rating << "/5 | "
                  << r.text << " (" << r.createdAt << ")\n";
    }
}

// ---------------------------------------------------------------------------
// InventoryService
// ---------------------------------------------------------------------------
int InventoryService::totalStock(int productId) const {
    Statement s(db_.handle(), "SELECT COALESCE(SUM(quantity), 0) FROM inventory WHERE product_id = ?;");
    s.bind(1, productId);
    return s.step() ? s.integer(0) : 0;
}

int InventoryService::availableStock(int productId) const {
    Statement s(db_.handle(),
                "SELECT COALESCE(SUM(quantity - reserved_quantity), 0) FROM inventory WHERE product_id = ?;");
    s.bind(1, productId);
    return s.step() ? s.integer(0) : 0;
}

int InventoryService::availableAt(int productId, int warehouseId) const {
    Statement s(db_.handle(),
                "SELECT COALESCE(quantity - reserved_quantity, 0) FROM inventory "
                "WHERE product_id = ? AND warehouse_id = ?;");
    s.bind(1, productId);
    s.bind(2, warehouseId);
    return s.step() ? s.integer(0) : 0;
}

std::vector<InventoryRow> InventoryService::list(const std::string& keyword) const {
    Statement s(db_.handle(),
                "SELECT p.product_id, p.name, w.warehouse_id, w.city, "
                "i.quantity, i.reserved_quantity, i.reorder_point, i.safety_stock "
                "FROM inventory i "
                "JOIN products p ON p.product_id = i.product_id "
                "JOIN warehouses w ON w.warehouse_id = i.warehouse_id "
                "WHERE p.name LIKE ? ORDER BY p.name, w.city;");
    s.bind(1, "%" + trim(keyword) + "%");
    std::vector<InventoryRow> out;
    while (s.step()) {
        out.push_back({s.integer(0), s.text(1), s.integer(2), s.text(3),
                       s.integer(4), s.integer(5), s.integer(6), s.integer(7)});
    }
    return out;
}

std::vector<Warehouse> InventoryService::warehouses() const {
    Statement s(db_.handle(),
                "SELECT warehouse_id, name, city, latitude, longitude, capacity "
                "FROM warehouses ORDER BY city;");
    std::vector<Warehouse> out;
    while (s.step()) {
        out.push_back({s.integer(0), s.text(1), s.text(2), s.real(3), s.real(4), s.integer(5)});
    }
    return out;
}

std::vector<Supplier> InventoryService::suppliers() const {
    Statement s(db_.handle(),
                "SELECT supplier_id, name, contact, rating, reliability_score "
                "FROM suppliers WHERE active = 1 ORDER BY name;");
    std::vector<Supplier> out;
    while (s.step()) {
        out.push_back({s.integer(0), s.text(1), s.text(2), s.real(3), s.real(4)});
    }
    return out;
}

std::vector<int> InventoryService::salesByDay(int productId, int numberOfDays) const {
    numberOfDays = std::clamp(numberOfDays, 1, 365);
    const std::string startDate = dateDaysAgo(numberOfDays - 1);

    // Single grouped query replaces per-day SQL round-trips.
    Statement s(db_.handle(),
                "SELECT date(sold_at), COALESCE(SUM(quantity), 0) "
                "FROM sales_history "
                "WHERE product_id = ? AND date(sold_at) >= date(?) "
                "GROUP BY date(sold_at);");
    s.bind(1, productId);
    s.bind(2, startDate);

    std::unordered_map<std::string, int> qtyByDate;
    while (s.step()) {
        qtyByDate[s.text(0)] = s.integer(1);
    }

    std::vector<int> result;
    result.reserve(static_cast<size_t>(numberOfDays));
    for (int day = numberOfDays - 1; day >= 0; --day) {
        const std::string d = dateDaysAgo(day);
        auto it = qtyByDate.find(d);
        result.push_back(it != qtyByDate.end() ? it->second : 0);
    }
    return result;
}

int InventoryService::daysSinceLastSale(int productId) const {
    Statement s(db_.handle(), "SELECT date(MAX(sold_at)) FROM sales_history WHERE product_id = ?;");
    s.bind(1, productId);
    if (!s.step() || s.isNull(0) || s.text(0).empty()) return 9999;

    const auto lastDay = parseUtcDate(s.text(0));
    if (!lastDay) return 9999;
    const auto today = std::chrono::floor<std::chrono::days>(std::chrono::system_clock::now());
    return std::max(0, static_cast<int>((today - *lastDay).count()));
}

int InventoryService::primarySupplierLeadTime(int productId) const {
    Statement s(db_.handle(),
                "SELECT COALESCE(MIN(lead_time_days), 4) "
                "FROM supplier_products sp JOIN suppliers su ON su.supplier_id = sp.supplier_id "
                "WHERE sp.product_id = ? AND su.active = 1;");
    s.bind(1, productId);
    return s.step() ? s.integer(0) : 4;
}

std::vector<SupplierQuote> InventoryService::supplierQuotes(int productId) const {
    Statement s(db_.handle(),
                "SELECT su.supplier_id, su.name, su.contact, su.rating, su.reliability_score, "
                "sp.unit_price, sp.minimum_order_quantity, sp.lead_time_days "
                "FROM supplier_products sp JOIN suppliers su ON su.supplier_id = sp.supplier_id "
                "WHERE sp.product_id = ? AND su.active = 1;");
    s.bind(1, productId);
    std::vector<SupplierQuote> out;
    while (s.step()) {
        out.push_back({Supplier{s.integer(0), s.text(1), s.text(2), s.real(3), s.real(4)},
                       s.real(5), s.integer(6), s.integer(7), 0.0});
    }
    return out;
}

void InventoryService::adjustStockInTx(int productId, int warehouseId, int delta,
                                       const std::string& type, const std::string& refType,
                                       int refId, const std::string& note) {
    if (!db_.inTransaction()) throw DbError("Inventory update must execute inside a transaction.");
    if (delta == 0) throw ValidationError("Stock adjustment cannot be zero.");
    if (!isValidMovementType(type)) throw ValidationError("Invalid stock movement type.");

    Statement exists(db_.handle(),
                     "SELECT quantity, reserved_quantity FROM inventory "
                     "WHERE product_id = ? AND warehouse_id = ?;");
    exists.bind(1, productId);
    exists.bind(2, warehouseId);

    int qty = 0;
    int reserved = 0;
    const bool hasRow = exists.step();
    if (hasRow) {
        qty = exists.integer(0);
        reserved = exists.integer(1);
    } else {
        Statement p(db_.handle(), "SELECT COUNT(*) FROM products WHERE product_id = ? AND active = 1;");
        p.bind(1, productId);
        Statement w(db_.handle(), "SELECT COUNT(*) FROM warehouses WHERE warehouse_id = ?;");
        w.bind(1, warehouseId);
        if (!p.step() || p.integer(0) == 0 || !w.step() || w.integer(0) == 0) {
            throw ValidationError("Unknown product or warehouse.");
        }
        if (delta < 0) {
            throw ValidationError("Cannot remove stock from a warehouse inventory row that does not exist.");
        }
        Statement ins(db_.handle(), "INSERT INTO inventory(product_id, warehouse_id, quantity) VALUES (?, ?, 0);");
        ins.bind(1, productId);
        ins.bind(2, warehouseId);
        ins.execute();
    }

    if (qty + delta < reserved || qty + delta < 0) {
        throw ValidationError("Insufficient available stock; inventory cannot drop below zero or reserved units.");
    }

    if (delta > 0) {
        Statement cap(db_.handle(),
                      "SELECT w.capacity, COALESCE(SUM(i.quantity), 0) "
                      "FROM warehouses w LEFT JOIN inventory i ON i.warehouse_id = w.warehouse_id "
                      "WHERE w.warehouse_id = ? GROUP BY w.warehouse_id;");
        cap.bind(1, warehouseId);
        if (!cap.step()) throw ValidationError("Warehouse not found.");
        if (cap.integer(1) + delta > cap.integer(0)) {
            throw ValidationError("Warehouse capacity would be exceeded.");
        }
    }

    Statement upd(db_.handle(),
                  "UPDATE inventory SET quantity = quantity + ?, updated_at = CURRENT_TIMESTAMP "
                  "WHERE product_id = ? AND warehouse_id = ?;");
    upd.bind(1, delta);
    upd.bind(2, productId);
    upd.bind(3, warehouseId);
    upd.execute();

    Statement mov(db_.handle(),
                  "INSERT INTO stock_movements(product_id, warehouse_id, movement_type, quantity_delta, "
                  "reference_type, reference_id, note) VALUES (?, ?, ?, ?, ?, ?, ?);");
    mov.bind(1, productId);
    mov.bind(2, warehouseId);
    mov.bind(3, type);
    mov.bind(4, delta);
    mov.bind(5, refType);
    if (refId > 0) mov.bind(6, refId);
    else mov.bindNull(6);
    mov.bind(7, note);
    mov.execute();
}

void InventoryService::applySaleAllocation(int productId, int warehouseId, int quantity, int orderId) {
    if (quantity <= 0) throw ValidationError("Sale quantity must be positive.");
    adjustStockInTx(productId, warehouseId, -quantity, "SALE", "ORDER", orderId, "Customer order");
}

void InventoryService::recordSaleHistory(int productId, int quantity, int orderId, double unitPrice) {
    if (!db_.inTransaction()) throw DbError("recordSaleHistory must execute inside a transaction.");
    Statement s(db_.handle(),
                "INSERT INTO sales_history(product_id, order_id, quantity, unit_price, sold_at) "
                "VALUES (?, ?, ?, ?, CURRENT_TIMESTAMP);");
    s.bind(1, productId);
    s.bind(2, orderId);
    s.bind(3, quantity);
    s.bind(4, unitPrice);
    s.execute();
}

void InventoryService::adjustStock(const User& actor, int productId, int warehouseId, int delta,
                                   const std::string& type, const std::string& note) {
    requireAdmin(actor);
    Transaction tx(db_);
    adjustStockInTx(productId, warehouseId, delta, type, "ADMIN", actor.id(), note);
    tx.commit();

    int maxRop = 0;
    {
        Statement r(db_.handle(), "SELECT COALESCE(MAX(reorder_point), 0) FROM inventory WHERE product_id = ?;");
        r.bind(1, productId);
        if (r.step()) maxRop = r.integer(0);
    }
    const int newStock = availableStock(productId);
    if (maxRop > 0 && newStock <= maxRop) {
        notifications_.notify("WARNING",
                              "Product #" + std::to_string(productId) +
                                  " available stock is at/below its reorder point (" +
                                  std::to_string(newStock) + " units).");
    }
}

void InventoryService::transferStock(const User& actor, int productId, int sourceWarehouseId,
                                     int destinationWarehouseId, int quantity) {
    requireAdmin(actor);
    if (quantity <= 0) throw ValidationError("Transfer quantity must be positive.");
    if (sourceWarehouseId == destinationWarehouseId) {
        throw ValidationError("Source and destination warehouses must differ.");
    }

    Transaction tx(db_);
    adjustStockInTx(productId, sourceWarehouseId, -quantity, "TRANSFER_OUT", "TRANSFER", 0,
                    "Inter-warehouse transfer");
    adjustStockInTx(productId, destinationWarehouseId, quantity, "TRANSFER_IN", "TRANSFER", 0,
                    "Inter-warehouse transfer");
    tx.commit();

    notifications_.notify("INFO",
                          "Transferred " + std::to_string(quantity) + " units of product #" +
                              std::to_string(productId) + " between warehouses.");
}

void InventoryService::addWarehouse(const User& actor, const std::string& rawName, const std::string& rawCity,
                                    double latitude, double longitude, int capacity) {
    requireAdmin(actor);
    const std::string name = trim(rawName);
    const std::string city = trim(rawCity);
    if (name.empty() || city.empty() || capacity < 0) {
        throw ValidationError("Warehouse name/city are required and capacity must not be negative.");
    }
    if (!std::isfinite(latitude) || !std::isfinite(longitude) ||
        latitude < -90.0 || latitude > 90.0 || longitude < -180.0 || longitude > 180.0) {
        throw ValidationError("Latitude must be in [-90, 90] and longitude in [-180, 180].");
    }
    {
        Statement dup(db_.handle(), "SELECT COUNT(*) FROM warehouses WHERE city = ? COLLATE NOCASE;");
        dup.bind(1, city);
        if (dup.step() && dup.integer(0) > 0) {
            throw ValidationError("A warehouse in that city already exists.");
        }
    }

    Statement s(db_.handle(),
                "INSERT INTO warehouses(name, city, latitude, longitude, capacity) VALUES (?, ?, ?, ?, ?);");
    s.bind(1, name);
    s.bind(2, city);
    s.bind(3, latitude);
    s.bind(4, longitude);
    s.bind(5, capacity);
    s.execute();
}

void InventoryService::addSupplier(const User& actor, const std::string& rawName, const std::string& contact,
                                   double rating, double reliability) {
    requireAdmin(actor);
    const std::string name = trim(rawName);
    if (name.empty() || !std::isfinite(rating) || !std::isfinite(reliability) ||
        rating < 0.0 || rating > 5.0 || reliability < 0.0 || reliability > 100.0) {
        throw ValidationError("Invalid supplier details (rating 0-5, reliability 0-100).");
    }
    Statement s(db_.handle(),
                "INSERT INTO suppliers(name, contact, rating, reliability_score) VALUES (?, ?, ?, ?);");
    s.bind(1, name);
    s.bind(2, trim(contact));
    s.bind(3, rating);
    s.bind(4, reliability);
    s.execute();
}

void InventoryService::linkSupplierProduct(const User& actor, int supplierId, int productId,
                                           double price, int moq, int leadTimeDays) {
    requireAdmin(actor);
    if (!std::isfinite(price) || price < 0.0 || moq <= 0 || leadTimeDays < 0) {
        throw ValidationError("Invalid supplier-product commercial terms.");
    }
    {
        Statement sc(db_.handle(), "SELECT COUNT(*) FROM suppliers WHERE supplier_id = ? AND active = 1;");
        sc.bind(1, supplierId);
        Statement pc(db_.handle(), "SELECT COUNT(*) FROM products WHERE product_id = ? AND active = 1;");
        pc.bind(1, productId);
        if (!sc.step() || sc.integer(0) == 0 || !pc.step() || pc.integer(0) == 0) {
            throw ValidationError("Unknown active supplier or product.");
        }
    }

    Statement s(db_.handle(),
                "INSERT INTO supplier_products(supplier_id, product_id, unit_price, minimum_order_quantity, lead_time_days) "
                "VALUES (?, ?, ?, ?, ?) "
                "ON CONFLICT(supplier_id, product_id) DO UPDATE SET "
                "unit_price = excluded.unit_price, "
                "minimum_order_quantity = excluded.minimum_order_quantity, "
                "lead_time_days = excluded.lead_time_days;");
    s.bind(1, supplierId);
    s.bind(2, productId);
    s.bind(3, price);
    s.bind(4, moq);
    s.bind(5, leadTimeDays);
    s.execute();
}

void InventoryService::showRecentMovements(const User& actor, int limit) const {
    requireAdmin(actor);
    Statement s(db_.handle(),
                "SELECT sm.movement_id, p.name, w.city, sm.movement_type, sm.quantity_delta, "
                "sm.reference_type, COALESCE(sm.reference_id, 0), sm.note, sm.created_at "
                "FROM stock_movements sm "
                "JOIN products p ON p.product_id = sm.product_id "
                "JOIN warehouses w ON w.warehouse_id = sm.warehouse_id "
                "ORDER BY sm.movement_id DESC LIMIT ?;");
    s.bind(1, std::max(1, limit));
    std::cout << "\nRecent stock movements\n";
    bool any = false;
    while (s.step()) {
        any = true;
        std::cout << "#" << s.integer(0) << " | " << s.text(1) << " | " << s.text(2)
                  << " | " << s.text(3) << " | delta " << s.integer(4)
                  << " | " << s.text(5) << " #" << s.integer(6)
                  << " | " << s.text(7) << " | " << s.text(8) << "\n";
    }
    if (!any) std::cout << "No stock movements recorded yet.\n";
}

// ---------------------------------------------------------------------------
// Payments
// ---------------------------------------------------------------------------
bool UPIPayment::processPayment(double amount) const { return std::isfinite(amount) && amount >= 0.0; }
bool CardPayment::processPayment(double amount) const { return std::isfinite(amount) && amount >= 0.0; }
bool CODPayment::processPayment(double amount) const { return std::isfinite(amount) && amount >= 0.0; }

std::unique_ptr<Payment> PaymentFactory::create(const std::string& rawMethod) {
    const std::string methodName = lower(trim(rawMethod));
    if (methodName == "upi") return std::make_unique<UPIPayment>();
    if (methodName == "card") return std::make_unique<CardPayment>();
    if (methodName == "cod") return std::make_unique<CODPayment>();
    throw ValidationError("Unsupported payment method. Use UPI, CARD, or COD.");
}

// ---------------------------------------------------------------------------
// ECommerceService
// ---------------------------------------------------------------------------
Cart ECommerceService::getCart(int customerId) const {
    Cart cart(customerId);
    Statement c(db_.handle(),
                "SELECT cart_id FROM carts WHERE customer_id = ? AND status = 'ACTIVE' "
                "ORDER BY cart_id DESC LIMIT 1;");
    c.bind(1, customerId);
    if (!c.step()) return cart;

    const int cartId = c.integer(0);
    Statement lines(db_.handle(),
                    "SELECT ci.product_id, p.name, p.price, ci.quantity "
                    "FROM cart_items ci JOIN products p ON p.product_id = ci.product_id "
                    "WHERE ci.cart_id = ? ORDER BY p.name;");
    lines.bind(1, cartId);
    while (lines.step()) {
        cart.addItem(CartItem(lines.integer(0), lines.text(1), lines.real(2), lines.integer(3)));
    }
    return cart;
}

void ECommerceService::addToCart(const User& actor, int productId, int quantity) {
    requireCustomer(actor);
    if (quantity <= 0) throw ValidationError("Quantity must be positive.");
    (void)products_.get(productId);

    Transaction tx(db_);
    int cartId = 0;
    {
        Statement c(db_.handle(),
                    "SELECT cart_id FROM carts WHERE customer_id = ? AND status = 'ACTIVE' "
                    "ORDER BY cart_id DESC LIMIT 1;");
        c.bind(1, actor.id());
        if (c.step()) {
            cartId = c.integer(0);
        } else {
            Statement ins(db_.handle(), "INSERT INTO carts(customer_id, status) VALUES (?, 'ACTIVE');");
            ins.bind(1, actor.id());
            ins.execute();
            cartId = static_cast<int>(db_.lastInsertId());
        }
    }

    int existingQty = 0;
    {
        Statement existing(db_.handle(),
                           "SELECT quantity FROM cart_items WHERE cart_id = ? AND product_id = ?;");
        existing.bind(1, cartId);
        existing.bind(2, productId);
        if (existing.step()) existingQty = existing.integer(0);
    }

    if (existingQty + quantity > inventory_.availableStock(productId)) {
        throw ValidationError("Requested cart quantity exceeds currently available stock.");
    }

    Statement up(db_.handle(),
                 "INSERT INTO cart_items(cart_id, product_id, quantity) VALUES (?, ?, ?) "
                 "ON CONFLICT(cart_id, product_id) DO UPDATE SET quantity = quantity + excluded.quantity;");
    up.bind(1, cartId);
    up.bind(2, productId);
    up.bind(3, quantity);
    up.execute();
    tx.commit();
}

void ECommerceService::removeFromCart(const User& actor, int productId) {
    requireCustomer(actor);
    Statement s(db_.handle(),
                "DELETE FROM cart_items "
                "WHERE cart_id IN (SELECT cart_id FROM carts WHERE customer_id = ? AND status = 'ACTIVE') "
                "AND product_id = ?;");
    s.bind(1, actor.id());
    s.bind(2, productId);
    s.execute();
}

void ECommerceService::showCart(const User& actor) const {
    requireCustomer(actor);
    const Cart cart = getCart(actor.id());
    std::cout << "\nYour cart\n"
              << "ID  Product                         Price        Qty       Subtotal\n";
    if (cart.empty()) {
        std::cout << "Cart is empty.\n";
        return;
    }
    for (const auto& item : cart.items()) {
        std::cout << std::left << std::setw(4) << item.productId()
                  << std::setw(32) << item.name()
                  << std::setw(13) << money(item.unitPrice())
                  << std::setw(10) << item.quantity()
                  << money(item.subtotal()) << "\n";
    }
    std::cout << "Total: " << money(cart.total()) << "\n";
}

int ECommerceService::checkout(const User& actor, const std::string& rawCity, const Payment& payment) {
    requireCustomer(actor);
    const std::string destinationCity = trim(rawCity);
    if (destinationCity.empty()) throw ValidationError("Destination city is required.");

    Transaction tx(db_);

    Statement c(db_.handle(),
                "SELECT cart_id FROM carts WHERE customer_id = ? AND status = 'ACTIVE' "
                "ORDER BY cart_id DESC LIMIT 1;");
    c.bind(1, actor.id());
    if (!c.step()) throw ValidationError("Cart is empty.");
    const int cartId = c.integer(0);

    const Cart cart = getCart(actor.id());
    if (cart.empty()) throw ValidationError("Cart is empty.");
    const double total = cart.total();

    for (const auto& item : cart.items()) {
        if (inventory_.availableStock(item.productId()) < item.quantity()) {
            throw ValidationError("Insufficient available stock for: " + item.name());
        }
    }

    if (!payment.processPayment(total)) {
        throw ValidationError("Payment simulation failed.");
    }

    Statement order(db_.handle(),
                    "INSERT INTO orders(customer_id, destination_city, total_amount, status) "
                    "VALUES (?, ?, ?, 'CONFIRMED');");
    order.bind(1, actor.id());
    order.bind(2, destinationCity);
    order.bind(3, total);
    order.execute();
    const int orderId = static_cast<int>(db_.lastInsertId());

    Statement pay(db_.handle(),
                  "INSERT INTO payments(order_id, method, amount, status) VALUES (?, ?, ?, ?);");
    pay.bind(1, orderId);
    pay.bind(2, payment.method());
    pay.bind(3, total);
    pay.bind(4, payment.initialStatus());
    pay.execute();

    bool usedFallbackCity = false;
    for (const auto& item : cart.items()) {
        const auto allocations = optimizer_.allocate(item.productId(), item.quantity(), destinationCity);
        for (const auto& alloc : allocations) {
            if (alloc.usedFallbackCity) usedFallbackCity = true;

            Statement oi(db_.handle(),
                         "INSERT INTO order_items(order_id, product_id, warehouse_id, quantity, unit_price) "
                         "VALUES (?, ?, ?, ?, ?);");
            oi.bind(1, orderId);
            oi.bind(2, item.productId());
            oi.bind(3, alloc.warehouseId);
            oi.bind(4, alloc.quantity);
            oi.bind(5, item.unitPrice());
            oi.execute();

            inventory_.applySaleAllocation(item.productId(), alloc.warehouseId, alloc.quantity, orderId);
        }
        inventory_.recordSaleHistory(item.productId(), item.quantity(), orderId, item.unitPrice());
    }

    Statement close(db_.handle(), "UPDATE carts SET status = 'CHECKED_OUT' WHERE cart_id = ?;");
    close.bind(1, cartId);
    close.execute();

    Statement clear(db_.handle(), "DELETE FROM cart_items WHERE cart_id = ?;");
    clear.bind(1, cartId);
    clear.execute();

    Statement newCart(db_.handle(), "INSERT INTO carts(customer_id, status) VALUES (?, 'ACTIVE');");
    newCart.bind(1, actor.id());
    newCart.execute();

    tx.commit();

    if (usedFallbackCity) {
        std::cout << "Note: destination city was not found in the route lookup; "
                     "warehouse scoring used Pune coordinates as a fallback.\n";
    }
    notifications_.notify("SUCCESS",
                          "Order #" + std::to_string(orderId) + " placed; total " + money(total) + ".",
                          actor.id());
    return orderId;
}

void ECommerceService::showOrders(const User& actor) const {
    requireCustomer(actor);
    Statement s(db_.handle(),
                "SELECT order_id, created_at, total_amount, status, destination_city "
                "FROM orders WHERE customer_id = ? ORDER BY order_id DESC;");
    s.bind(1, actor.id());
    bool found = false;
    std::cout << "\nYour orders\n"
              << "Order ID   Date                 Total          Status       Destination\n";
    while (s.step()) {
        found = true;
        std::cout << std::left << std::setw(11) << s.integer(0)
                  << std::setw(21) << s.text(1)
                  << std::setw(15) << money(s.real(2))
                  << std::setw(13) << s.text(3)
                  << s.text(4) << "\n";
    }
    if (!found) std::cout << "No orders found.\n";
}

void ECommerceService::showAllOrders(const User& actor) const {
    requireAdmin(actor);
    Statement s(db_.handle(),
                "SELECT o.order_id, u.name, o.created_at, o.total_amount, o.status, o.destination_city "
                "FROM orders o JOIN users u ON u.user_id = o.customer_id "
                "ORDER BY o.order_id DESC LIMIT 30;");
    bool found = false;
    std::cout << "\nRecent orders\n"
              << "ID    Customer              Total          Status       Destination\n";
    while (s.step()) {
        found = true;
        std::cout << std::left << std::setw(6) << s.integer(0)
                  << std::setw(22) << s.text(1)
                  << std::setw(15) << money(s.real(3))
                  << std::setw(13) << s.text(4)
                  << s.text(5) << "\n";
    }
    if (!found) std::cout << "No orders found.\n";
}

void ECommerceService::showOrder(const User& actor, int orderId) const {
    std::string sql =
        "SELECT o.order_id, o.customer_id, o.destination_city, o.total_amount, o.status, o.created_at "
        "FROM orders o WHERE o.order_id = ?";
    if (actor.role() != "ADMIN") {
        requireCustomer(actor);
        sql += " AND o.customer_id = ?";
    }
    sql += ";";

    Statement s(db_.handle(), sql);
    s.bind(1, orderId);
    if (actor.role() != "ADMIN") s.bind(2, actor.id());
    if (!s.step()) throw ValidationError("Order not found.");

    std::cout << "Order #" << s.integer(0) << " | " << s.text(4) << " | " << s.text(5)
              << " | Destination: " << s.text(2) << " | Total: " << money(s.real(3)) << "\n";

    Statement items(db_.handle(),
                    "SELECT oi.order_item_id, p.name, oi.quantity, oi.unit_price, COALESCE(w.city, '-') "
                    "FROM order_items oi "
                    "JOIN products p ON p.product_id = oi.product_id "
                    "LEFT JOIN warehouses w ON w.warehouse_id = oi.warehouse_id "
                    "WHERE oi.order_id = ?;");
    items.bind(1, orderId);
    while (items.step()) {
        std::cout << "  Order-item #" << items.integer(0) << " | " << items.text(1)
                  << " x" << items.integer(2) << " @ " << money(items.real(3))
                  << " | fulfilled from " << items.text(4) << "\n";
    }
}

void ECommerceService::updateOrderStatus(const User& actor, int orderId, const std::string& newStatus) {
    requireAdmin(actor);
    static const std::set<std::string> valid{"CONFIRMED", "PROCESSING", "SHIPPED", "DELIVERED"};
    if (!valid.contains(newStatus)) throw ValidationError("Invalid shipping status.");

    Transaction tx(db_);
    Statement q(db_.handle(), "SELECT status, customer_id FROM orders WHERE order_id = ?;");
    q.bind(1, orderId);
    if (!q.step()) throw ValidationError("Order not found.");

    const std::string currentStatus = q.text(0);
    const int customerId = q.integer(1);
    if (!isValidOrderTransition(currentStatus, newStatus)) {
        throw ValidationError("Cannot transition order #" + std::to_string(orderId) +
                              " from " + currentStatus + " to " + newStatus + ".");
    }

    Statement u(db_.handle(), "UPDATE orders SET status = ? WHERE order_id = ? AND status = ?;");
    u.bind(1, newStatus);
    u.bind(2, orderId);
    u.bind(3, currentStatus);
    u.execute();
    if (db_.changes() == 0) throw ValidationError("Order status changed concurrently; retry.");

    // Mark COD payment collected upon delivery if still pending.
    if (newStatus == "DELIVERED") {
        Statement p(db_.handle(),
                    "UPDATE payments SET status = 'SUCCESS' "
                    "WHERE order_id = ? AND method = 'COD' AND status = 'PENDING';");
        p.bind(1, orderId);
        p.execute();
    }

    tx.commit();
    notifications_.notify("INFO", "Order #" + std::to_string(orderId) + " updated to " + newStatus + ".", customerId);
}

void ECommerceService::cancelOrder(const User& actor, int orderId) {
    requireCustomer(actor);
    Transaction tx(db_);

    Statement order(db_.handle(), "SELECT status FROM orders WHERE order_id = ? AND customer_id = ?;");
    order.bind(1, orderId);
    order.bind(2, actor.id());
    if (!order.step()) throw ValidationError("Order not found.");

    const std::string status = order.text(0);
    if (status != "PLACED" && status != "CONFIRMED") {
        throw ValidationError("Only PLACED or CONFIRMED orders can be cancelled.");
    }

    struct RestoreLine { int productId; int warehouseId; int quantity; };
    std::vector<RestoreLine> lines;
    {
        Statement items(db_.handle(),
                        "SELECT product_id, warehouse_id, quantity FROM order_items WHERE order_id = ?;");
        items.bind(1, orderId);
        while (items.step()) {
            lines.push_back({items.integer(0), items.integer(1), items.integer(2)});
        }
    }

    // Restore stock via InventoryService so warehouse capacity limits are enforced.
    for (const auto& line : lines) {
        inventory_.adjustStockInTx(line.productId, line.warehouseId, line.quantity,
                                   "ADJUSTMENT", "ORDER", orderId, "Order cancellation reversal");
    }

    Statement u(db_.handle(), "UPDATE orders SET status = 'CANCELLED' WHERE order_id = ?;");
    u.bind(1, orderId);
    u.execute();

    Statement pay(db_.handle(),
                  "UPDATE payments SET status = CASE WHEN status = 'SUCCESS' THEN 'REFUNDED' ELSE 'CANCELLED' END "
                  "WHERE order_id = ?;");
    pay.bind(1, orderId);
    pay.execute();

    tx.commit();
    notifications_.notify("INFO",
                          "Order #" + std::to_string(orderId) + " cancelled and stock restored.",
                          actor.id());
}

void ECommerceService::addWishlist(const User& actor, int productId) {
    requireCustomer(actor);
    const Product p = products_.get(productId);
    Statement s(db_.handle(), "INSERT OR IGNORE INTO wishlist(customer_id, product_id) VALUES (?, ?);");
    s.bind(1, actor.id());
    s.bind(2, productId);
    s.execute();
    std::cout << p.name << " added to wishlist.\n";
}

void ECommerceService::removeWishlist(const User& actor, int productId) {
    requireCustomer(actor);
    Statement s(db_.handle(), "DELETE FROM wishlist WHERE customer_id = ? AND product_id = ?;");
    s.bind(1, actor.id());
    s.bind(2, productId);
    s.execute();
}

void ECommerceService::showWishlist(const User& actor) const {
    requireCustomer(actor);
    Statement s(db_.handle(),
                "SELECT p.product_id, p.name, p.price, "
                "COALESCE((SELECT SUM(quantity - reserved_quantity) FROM inventory WHERE product_id = p.product_id), 0) "
                "FROM wishlist w JOIN products p ON p.product_id = w.product_id "
                "WHERE w.customer_id = ? AND p.active = 1 ORDER BY p.name;");
    s.bind(1, actor.id());
    bool any = false;
    while (s.step()) {
        any = true;
        std::cout << s.integer(0) << " | " << s.text(1) << " | " << money(s.real(2))
                  << " | available stock " << s.integer(3) << "\n";
    }
    if (!any) std::cout << "Wishlist is empty.\n";
}

void ECommerceService::addReview(const User& actor, int productId, int rating, const std::string& text) {
    requireCustomer(actor);
    if (rating < 1 || rating > 5) throw ValidationError("Rating must be between 1 and 5.");
    (void)products_.get(productId);

    // Enforce verified-purchase eligibility before saving a review.
    Statement purchased(db_.handle(),
                        "SELECT COUNT(*) FROM orders o "
                        "JOIN order_items oi ON oi.order_id = o.order_id "
                        "WHERE o.customer_id = ? AND oi.product_id = ? "
                        "AND o.status IN ('CONFIRMED', 'PROCESSING', 'SHIPPED', 'DELIVERED');");
    purchased.bind(1, actor.id());
    purchased.bind(2, productId);
    if (!purchased.step() || purchased.integer(0) == 0) {
        throw ValidationError("Only customers who purchased this product can write a review.");
    }

    Statement s(db_.handle(),
                "INSERT INTO reviews(customer_id, product_id, rating, review_text) VALUES (?, ?, ?, ?) "
                "ON CONFLICT(customer_id, product_id) DO UPDATE SET "
                "rating = excluded.rating, review_text = excluded.review_text, created_at = CURRENT_TIMESTAMP;");
    s.bind(1, actor.id());
    s.bind(2, productId);
    s.bind(3, rating);
    s.bind(4, trim(text));
    s.execute();
}

int ECommerceService::requestReturn(const User& actor, int orderItemId, int quantity, const std::string& rawReason) {
    requireCustomer(actor);
    const std::string reason = trim(rawReason);
    if (quantity <= 0 || reason.empty()) {
        throw ValidationError("Return quantity and reason are required.");
    }

    Transaction tx(db_);
    Statement q(db_.handle(),
                "SELECT oi.order_id, oi.quantity, o.status, o.customer_id "
                "FROM order_items oi JOIN orders o ON o.order_id = oi.order_id "
                "WHERE oi.order_item_id = ?;");
    q.bind(1, orderItemId);
    if (!q.step() || q.integer(3) != actor.id()) {
        throw ValidationError("Order item not found for this customer.");
    }

    const int orderId = q.integer(0);
    const int purchasedQty = q.integer(1);
    const std::string orderStatus = q.text(2);
    if (orderStatus != "DELIVERED") {
        throw ValidationError("Returns are allowed only for DELIVERED orders (cancel undelivered orders instead).");
    }

    Statement prev(db_.handle(),
                   "SELECT COALESCE(SUM(quantity), 0) FROM returns "
                   "WHERE order_item_id = ? AND status <> 'REJECTED';");
    prev.bind(1, orderItemId);
    const int alreadyRequested = prev.step() ? prev.integer(0) : 0;
    if (alreadyRequested + quantity > purchasedQty) {
        throw ValidationError("Return quantity exceeds remaining eligible purchased quantity.");
    }

    Statement ins(db_.handle(),
                  "INSERT INTO returns(order_id, order_item_id, customer_id, reason, quantity) "
                  "VALUES (?, ?, ?, ?, ?);");
    ins.bind(1, orderId);
    ins.bind(2, orderItemId);
    ins.bind(3, actor.id());
    ins.bind(4, reason);
    ins.bind(5, quantity);
    ins.execute();
    const int returnId = static_cast<int>(db_.lastInsertId());

    tx.commit();
    notifications_.notify("INFO", "Return request #" + std::to_string(returnId) + " created.", actor.id());
    return returnId;
}

void ECommerceService::showReturnsForCustomer(const User& actor) const {
    requireCustomer(actor);
    Statement s(db_.handle(),
                "SELECT return_id, order_id, reason, condition_status, status, quantity, created_at "
                "FROM returns WHERE customer_id = ? ORDER BY return_id DESC;");
    s.bind(1, actor.id());
    bool any = false;
    while (s.step()) {
        any = true;
        std::cout << "Return #" << s.integer(0) << " | Order #" << s.integer(1)
                  << " | qty " << s.integer(5) << " | " << s.text(4)
                  << " | condition " << s.text(3) << " | " << s.text(2)
                  << " | " << s.text(6) << "\n";
    }
    if (!any) std::cout << "No return requests.\n";
}

// ---------------------------------------------------------------------------
// PurchaseOrderService (Admin Procurement + Supplier Portal)
// ---------------------------------------------------------------------------
int PurchaseOrderService::create(const User& actor, int supplierId, int productId, int warehouseId,
                                 int quantity, double unitPrice) {
    requireAdmin(actor);
    if (quantity <= 0 || !std::isfinite(unitPrice) || unitPrice < 0.0) {
        throw ValidationError("Purchase quantity must be positive and unit cost must be finite and non-negative.");
    }

    Statement rel(db_.handle(),
                  "SELECT sp.lead_time_days, sp.minimum_order_quantity "
                  "FROM supplier_products sp JOIN suppliers su ON su.supplier_id = sp.supplier_id "
                  "WHERE sp.supplier_id = ? AND sp.product_id = ? AND su.active = 1;");
    rel.bind(1, supplierId);
    rel.bind(2, productId);
    if (!rel.step()) throw ValidationError("Active supplier is not linked to this product.");

    const int lead = rel.integer(0);
    const int moq = rel.integer(1);
    if (quantity < moq) {
        throw ValidationError("Purchase quantity (" + std::to_string(quantity) +
                              ") is below supplier MOQ (" + std::to_string(moq) + ").");
    }

    {
        Statement wh(db_.handle(), "SELECT COUNT(*) FROM warehouses WHERE warehouse_id = ?;");
        wh.bind(1, warehouseId);
        if (!wh.step() || wh.integer(0) == 0) throw ValidationError("Warehouse not found.");
    }

    Transaction tx(db_);
    Statement po(db_.handle(),
                 "INSERT INTO purchase_orders(supplier_id, status, expected_date, total_cost) "
                 "VALUES (?, 'APPROVED', ?, ?);");
    po.bind(1, supplierId);
    po.bind(2, dateDaysAgo(-lead) + " 17:00:00");
    po.bind(3, static_cast<double>(quantity) * unitPrice);
    po.execute();
    const int id = static_cast<int>(db_.lastInsertId());

    Statement line(db_.handle(),
                   "INSERT INTO purchase_order_items(purchase_order_id, product_id, warehouse_id, quantity, unit_price) "
                   "VALUES (?, ?, ?, ?, ?);");
    line.bind(1, id);
    line.bind(2, productId);
    line.bind(3, warehouseId);
    line.bind(4, quantity);
    line.bind(5, unitPrice);
    line.execute();
    tx.commit();

    notifications_.notify("INFO",
                          "Purchase order #" + std::to_string(id) + " created for " +
                              std::to_string(quantity) + " units (awaiting supplier confirmation).");
    return id;
}

int PurchaseOrderService::createFromRecommendation(const User& actor, const Recommendation& r, int warehouseId) {
    requireAdmin(actor);
    if (r.suggestedQuantity <= 0) throw ValidationError("No reorder quantity recommended for this product.");

    auto quotes = intelligence_.rankSuppliers(r.productId);
    if (quotes.empty()) throw ValidationError("No supplier is linked to this product.");

    SupplierQuote chosen = quotes.front();
    if (r.preferredSupplierId > 0) {
        for (const auto& q : quotes) {
            if (q.supplier.id == r.preferredSupplierId) {
                chosen = q;
                break;
            }
        }
    }

    if (warehouseId <= 0) {
        const auto wh = inventory_.warehouses();
        if (wh.empty()) throw ValidationError("No warehouse exists.");
        warehouseId = wh.front().id;
    }

    const int qty = std::max(r.suggestedQuantity, chosen.minimumOrderQuantity);
    return create(actor, chosen.supplier.id, r.productId, warehouseId, qty, chosen.unitPrice);
}

void PurchaseOrderService::showAll(const User& actor) const {
    requireAdmin(actor);
    Statement s(db_.handle(),
                "SELECT po.purchase_order_id, s.name, po.status, po.expected_date, po.total_cost "
                "FROM purchase_orders po JOIN suppliers s ON s.supplier_id = po.supplier_id "
                "ORDER BY po.purchase_order_id DESC;");
    bool any = false;
    std::cout << "\nPurchase orders\n"
              << "ID    Supplier                 Status       Expected              Total\n";
    while (s.step()) {
        any = true;
        std::cout << std::left << std::setw(6) << s.integer(0)
                  << std::setw(26) << s.text(1)
                  << std::setw(13) << s.text(2)
                  << std::setw(22) << s.text(3)
                  << money(s.real(4)) << "\n";
    }
    if (!any) std::cout << "No purchase orders.\n";
}

void PurchaseOrderService::showForSupplier(const User& actor) const {
    requireSupplier(actor);
    Statement s(db_.handle(),
                "SELECT po.purchase_order_id, po.status, po.expected_date, po.total_cost "
                "FROM purchase_orders po WHERE po.supplier_id = ? ORDER BY po.purchase_order_id DESC;");
    s.bind(1, actor.supplierId());
    bool any = false;
    std::cout << "\nYour supplier purchase orders\n"
              << "ID    Status       Expected              Total\n";
    while (s.step()) {
        any = true;
        std::cout << std::left << std::setw(6) << s.integer(0)
                  << std::setw(13) << s.text(1)
                  << std::setw(22) << s.text(2)
                  << money(s.real(3)) << "\n";
    }
    if (!any) std::cout << "No purchase orders assigned to this supplier.\n";
}

void PurchaseOrderService::confirmBySupplier(const User& actor, int purchaseOrderId) {
    requireSupplier(actor);
    Statement s(db_.handle(),
                "UPDATE purchase_orders SET status = 'ORDERED' "
                "WHERE purchase_order_id = ? AND supplier_id = ? AND status IN ('PENDING', 'APPROVED');");
    s.bind(1, purchaseOrderId);
    s.bind(2, actor.supplierId());
    s.execute();
    if (db_.changes() == 0) {
        throw ValidationError("Purchase order does not belong to this supplier or is not awaiting confirmation.");
    }
    notifications_.notify("INFO",
                          "Supplier confirmed purchase order #" + std::to_string(purchaseOrderId) +
                              " (now ORDERED).");
}

void PurchaseOrderService::receive(const User& actor, int purchaseOrderId) {
    requireAdmin(actor);
    Transaction tx(db_);

    Statement current(db_.handle(), "SELECT status FROM purchase_orders WHERE purchase_order_id = ?;");
    current.bind(1, purchaseOrderId);
    if (!current.step()) throw ValidationError("Purchase order not found.");

    const std::string status = current.text(0);
    if (status == "RECEIVED") throw ValidationError("Purchase order has already been received.");
    if (status == "CANCELLED") throw ValidationError("Cancelled purchase orders cannot be received.");
    if (status != "ORDERED") {
        throw ValidationError("Purchase order must be confirmed by the supplier (status ORDERED) before receiving.");
    }

    struct PoLine { int productId; int warehouseId; int quantity; };
    std::vector<PoLine> rows;
    {
        Statement items(db_.handle(),
                        "SELECT product_id, warehouse_id, quantity FROM purchase_order_items "
                        "WHERE purchase_order_id = ?;");
        items.bind(1, purchaseOrderId);
        while (items.step()) rows.push_back({items.integer(0), items.integer(1), items.integer(2)});
    }
    if (rows.empty()) throw ValidationError("Purchase order has no line items.");

    Statement guard(db_.handle(),
                    "UPDATE purchase_orders SET status = 'RECEIVED' "
                    "WHERE purchase_order_id = ? AND status = 'ORDERED';");
    guard.bind(1, purchaseOrderId);
    guard.execute();
    if (db_.changes() != 1) throw ValidationError("Purchase order state changed concurrently; retry.");

    for (const auto& line : rows) {
        inventory_.adjustStockInTx(line.productId, line.warehouseId, line.quantity,
                                   "PURCHASE", "PURCHASE_ORDER", purchaseOrderId,
                                   "Purchase order received");
    }

    tx.commit();
    notifications_.notify("SUCCESS",
                          "Purchase order #" + std::to_string(purchaseOrderId) +
                              " received; inventory was replenished.");
}

// ---------------------------------------------------------------------------
// ReturnService
// ---------------------------------------------------------------------------
void ReturnService::listPending(const User& actor) const {
    requireAdmin(actor);
    Statement s(db_.handle(),
                "SELECT r.return_id, r.order_id, u.name, p.name, r.quantity, r.reason "
                "FROM returns r "
                "JOIN users u ON u.user_id = r.customer_id "
                "JOIN order_items oi ON oi.order_item_id = r.order_item_id "
                "JOIN products p ON p.product_id = oi.product_id "
                "WHERE r.status = 'REQUESTED' ORDER BY r.return_id;");
    bool any = false;
    while (s.step()) {
        any = true;
        std::cout << "Return #" << s.integer(0) << " | Order #" << s.integer(1)
                  << " | " << s.text(2) << " | " << s.text(3) << " x" << s.integer(4)
                  << " | " << s.text(5) << "\n";
    }
    if (!any) std::cout << "No pending return requests.\n";
}

void ReturnService::process(const User& actor, int returnId, const std::string& condition) {
    requireAdmin(actor);
    static const std::set<std::string> valid{"NEW", "OPEN_BOX", "DAMAGED", "DEFECTIVE", "REPAIRABLE", "UNSELLABLE"};
    if (!valid.contains(condition)) throw ValidationError("Invalid return condition.");

    Transaction tx(db_);

    Statement q(db_.handle(),
                "SELECT r.quantity, oi.product_id, COALESCE(oi.warehouse_id, 0), r.status, r.customer_id "
                "FROM returns r JOIN order_items oi ON oi.order_item_id = r.order_item_id "
                "WHERE r.return_id = ?;");
    q.bind(1, returnId);
    if (!q.step()) throw ValidationError("Return request not found.");
    if (q.text(3) != "REQUESTED") throw ValidationError("Return has already been processed.");

    const int qty = q.integer(0);
    const int productId = q.integer(1);
    const int warehouseId = q.integer(2);
    const int customerId = q.integer(4);

    Statement u(db_.handle(),
                "UPDATE returns SET condition_status = ?, status = 'PROCESSED' "
                "WHERE return_id = ? AND status = 'REQUESTED';");
    u.bind(1, condition);
    u.bind(2, returnId);
    u.execute();
    if (db_.changes() != 1) throw ValidationError("Return was already processed concurrently.");

    if (condition == "NEW" || condition == "OPEN_BOX") {
        inventory_.adjustStockInTx(productId, warehouseId, qty, "RETURN", "RETURN", returnId,
                                   "Return #" + std::to_string(returnId) + " inspected as " + condition);
    }

    tx.commit();
    notifications_.notify("INFO",
                          "Return #" + std::to_string(returnId) + " processed as " + condition + ".",
                          customerId);
}

// ---------------------------------------------------------------------------
// DashboardService
// ---------------------------------------------------------------------------
namespace {

DashboardStats computeStats(Database& db, const std::vector<ProductAnalysis>& analyses) {
    DashboardStats d;
    {
        Statement s(db.handle(), "SELECT COUNT(*) FROM products WHERE active = 1;");
        if (s.step()) d.products = s.integer(0);
    }
    {
        Statement s(db.handle(), "SELECT COUNT(*) FROM orders;");
        if (s.step()) d.orders = s.integer(0);
    }
    {
        Statement s(db.handle(),
                    "SELECT COALESCE(SUM(total_amount), 0) FROM orders WHERE status <> 'CANCELLED';");
        if (s.step()) d.nonCancelledOrderValue = s.real(0);
    }
    {
        Statement s(db.handle(),
                    "SELECT COALESCE(SUM(amount), 0) FROM payments WHERE status = 'SUCCESS';");
        if (s.step()) d.collectedPayments = s.real(0);
    }
    {
        Statement s(db.handle(), "SELECT COALESCE(SUM(quantity), 0) FROM inventory;");
        if (s.step()) d.totalStock = s.integer(0);
    }
    {
        Statement s(db.handle(),
                    "SELECT COUNT(*) FROM ("
                    "SELECT p.product_id, COALESCE(SUM(i.quantity - i.reserved_quantity), 0) AS st, "
                    "COALESCE(MAX(i.reorder_point), 0) AS rop "
                    "FROM products p LEFT JOIN inventory i ON i.product_id = p.product_id "
                    "WHERE p.active = 1 GROUP BY p.product_id HAVING st <= rop AND rop > 0);");
        if (s.step()) d.lowStock = s.integer(0);
    }
    for (const auto& a : analyses) {
        if (a.deadStock) ++d.deadStock;
        if (a.riskLevel == "CRITICAL") ++d.criticalRisk;
    }
    {
        Statement s(db.handle(),
                    "SELECT COUNT(*) FROM purchase_orders WHERE status IN ('DRAFT', 'PENDING', 'APPROVED', 'ORDERED');");
        if (s.step()) d.pendingPurchaseOrders = s.integer(0);
    }
    {
        Statement s(db.handle(), "SELECT COUNT(*) FROM returns WHERE status = 'REQUESTED';");
        if (s.step()) d.pendingReturns = s.integer(0);
    }
    return d;
}

} // namespace

DashboardStats DashboardService::stats(const User& actor) const {
    requireAdmin(actor);
    return computeStats(db_, intelligence_.analyzeAll());
}

void DashboardService::print(const User& actor) const {
    requireAdmin(actor);
    const auto analyses = intelligence_.analyzeAll();
    const auto d = computeStats(db_, analyses);
    const int health = intelligence_.overallInventoryHealthScore(analyses);
    const auto recs = intelligence_.recommendations(analyses);

    std::cout << "\n==============================================================\n"
              << " SMARTSTOCK++ ADMIN DASHBOARD\n"
              << "==============================================================\n"
              << "Active products        : " << d.products << "\n"
              << "Orders                 : " << d.orders << "\n"
              << "Order value (active)   : " << money(d.nonCancelledOrderValue) << "\n"
              << "Collected payments     : " << money(d.collectedPayments) << "\n"
              << "Units in inventory     : " << d.totalStock << "\n"
              << "Low-stock products     : " << d.lowStock << "\n"
              << "Dead-stock products    : " << d.deadStock << "\n"
              << "Critical stock risks   : " << d.criticalRisk << "\n"
              << "Pending purchase orders: " << d.pendingPurchaseOrders << "\n"
              << "Pending returns        : " << d.pendingReturns << "\n"
              << "Inventory health       : " << health << "/100\n"
              << "--------------------------------------------------------------\n"
              << "TOP RECOMMENDATIONS\n";

    if (recs.empty()) {
        std::cout << "No immediate recommendation.\n";
    } else {
        int count = 0;
        for (const auto& r : recs) {
            std::cout << "- " << r.productName << " | " << r.type
                      << " | risk " << r.riskLevel << " (" << r.riskScore << ")"
                      << " | qty " << r.suggestedQuantity << " | " << r.reason;
            if (!r.preferredSupplierName.empty()) {
                std::cout << " | supplier " << r.preferredSupplierName;
            }
            std::cout << "\n";
            if (++count >= 10) break;
        }
    }
    std::cout << "==============================================================\n";
}

void DashboardService::exportCsv(const User& actor, const std::string& rawPath) const {
    requireAdmin(actor);
    const std::string path = trim(rawPath);
    if (path.empty()) throw ValidationError("CSV file path cannot be empty.");

    std::ofstream out(path);
    if (!out) throw ValidationError("Cannot write CSV file: " + path);

    out << "product_id,product_name,available_stock,physical_stock,average_daily_demand,"
           "reorder_point,eoq,risk_score,risk_level,dead_stock,health_score,recommendation\n";
    for (const auto& a : intelligence_.analyzeAll()) {
        out << a.productId << ","
            << csvEscape(a.productName) << ","
            << a.currentStock << ","
            << a.physicalStock << ","
            << a.averageDailyDemand << ","
            << a.reorderPoint << ","
            << a.eoq << ","
            << a.riskScore << ","
            << csvEscape(a.riskLevel) << ","
            << (a.deadStock ? "true" : "false") << ","
            << a.healthScore << ","
            << csvEscape(a.recommendation) << "\n";
    }
    std::cout << "Exported intelligence report to " << path << "\n";
}

void DashboardService::printSalesReport(const User& actor) const {
    requireAdmin(actor);
    Statement s(db_.handle(),
                "SELECT p.product_id, p.name, COALESCE(SUM(sh.quantity), 0) AS units, "
                "COALESCE(SUM(sh.quantity * CASE WHEN sh.unit_price > 0 THEN sh.unit_price ELSE p.price END), 0) AS sales "
                "FROM products p LEFT JOIN sales_history sh "
                "ON sh.product_id = p.product_id AND sh.sold_at >= datetime('now', '-30 days') "
                "WHERE p.active = 1 GROUP BY p.product_id, p.name ORDER BY units DESC;");
    std::cout << "\n30-day sales summary\n"
              << "Product                         Units      Sales\n";
    while (s.step()) {
        std::cout << std::left << std::setw(32) << s.text(1)
                  << std::setw(11) << s.integer(2)
                  << money(s.real(3)) << "\n";
    }
}

} // namespace smartstock

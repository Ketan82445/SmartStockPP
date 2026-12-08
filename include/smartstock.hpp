#pragma once

#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

struct sqlite3;
struct sqlite3_stmt;

namespace smartstock {

// ---------------------------------------------------------------------------
// Exceptions
// ---------------------------------------------------------------------------
class DbError : public std::runtime_error {
    using std::runtime_error::runtime_error;
};

class ValidationError : public std::runtime_error {
    using std::runtime_error::runtime_error;
};

// ---------------------------------------------------------------------------
// SQLite RAII Wrappers
// ---------------------------------------------------------------------------
class Statement {
public:
    Statement(sqlite3* db, const std::string& sql);
    ~Statement();
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;
    Statement(Statement&& other) noexcept;
    Statement& operator=(Statement&& other) noexcept;

    void bind(int index, int value);
    void bind(int index, long long value);
    void bind(int index, double value);
    void bind(int index, const std::string& value);
    void bindNull(int index);

    bool step();     // Returns true for SQLITE_ROW, false for SQLITE_DONE
    void execute();  // Runs a statement that does not return rows
    void reset();

    int integer(int column) const;
    long long integer64(int column) const;
    double real(int column) const;
    std::string text(int column) const;
    bool isNull(int column) const;

private:
    sqlite3* db_{};
    sqlite3_stmt* stmt_{};
};

class Database {
public:
    explicit Database(const std::string& path);
    ~Database();
    Database(const Database&) = delete;
    Database& operator=(const Database&) = delete;

    sqlite3* handle() const { return db_; }
    const std::string& path() const { return path_; }
    void exec(const std::string& sql) const;
    long long lastInsertId() const;
    int changes() const;

    bool inTransaction() const { return inTransaction_; }
    void setInTransaction(bool active) { inTransaction_ = active; }

    void initializeSchema(const std::string& schemaPath = "sql/schema.sql");
    void seedDemoData();

private:
    std::string path_;
    sqlite3* db_{};
    bool inTransaction_{false};

    void migrateSchemaIfNeeded();
};

class Transaction {
public:
    explicit Transaction(Database& db);
    ~Transaction();
    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;

    void commit();
    void rollback();

private:
    Database& db_;
    bool active_{true};
};

// ---------------------------------------------------------------------------
// Utility & Security Helpers
// ---------------------------------------------------------------------------
std::string hashPassword(const std::string& password);
bool verifyPassword(const std::string& password, const std::string& storedHash);
bool isLegacyPasswordHash(const std::string& storedHash);
std::string dateDaysAgo(int days);
std::string money(double value);
std::string lower(std::string value);
std::string trim(const std::string& value);
std::string csvEscape(const std::string& value);

// ---------------------------------------------------------------------------
// User Role Hierarchy (Inheritance & Polymorphism)
// ---------------------------------------------------------------------------
class User {
public:
    User(int id, std::string name, std::string email)
        : id_(id), name_(std::move(name)), email_(std::move(email)) {}
    virtual ~User() = default;

    int id() const { return id_; }
    const std::string& name() const { return name_; }
    const std::string& email() const { return email_; }

    virtual std::string role() const = 0;
    virtual std::string dashboardName() const = 0;
    virtual int supplierId() const { return 0; }

private:
    int id_;
    std::string name_;
    std::string email_;
};

class Customer : public User {
public:
    Customer(int id, std::string name, std::string email)
        : User(id, std::move(name), std::move(email)) {}
    std::string role() const override { return "CUSTOMER"; }
    std::string dashboardName() const override { return "Customer Store"; }
};

class Admin : public User {
public:
    Admin(int id, std::string name, std::string email)
        : User(id, std::move(name), std::move(email)) {}
    std::string role() const override { return "ADMIN"; }
    std::string dashboardName() const override { return "Administrator Control Centre"; }
};

class SupplierUser : public User {
public:
    SupplierUser(int id, std::string name, std::string email, int supplierId)
        : User(id, std::move(name), std::move(email)), supplierId_(supplierId) {}
    int supplierId() const override { return supplierId_; }
    std::string role() const override { return "SUPPLIER"; }
    std::string dashboardName() const override { return "Supplier Portal"; }

private:
    int supplierId_;
};

inline void requireAdmin(const User& actor) {
    if (actor.role() != "ADMIN") throw ValidationError("Administrator access required.");
}

inline void requireCustomer(const User& actor) {
    if (actor.role() != "CUSTOMER") throw ValidationError("Customer access required.");
}

inline void requireSupplier(const User& actor) {
    if (actor.role() != "SUPPLIER" || actor.supplierId() <= 0)
        throw ValidationError("Supplier access required.");
}

// ---------------------------------------------------------------------------
// Domain Data Types & Composition
// ---------------------------------------------------------------------------
struct Product {
    int id{};
    std::string name;
    std::string description;
    int categoryId{};
    std::string category;
    double price{};
    int stock{};
    double averageRating{};
};

class CartItem {
public:
    CartItem(int productId, std::string name, double unitPrice, int quantity)
        : productId_(productId), name_(std::move(name)), unitPrice_(unitPrice), quantity_(quantity) {
        if (productId_ <= 0 || quantity_ <= 0 || unitPrice_ < 0)
            throw ValidationError("Invalid cart item.");
    }
    int productId() const { return productId_; }
    const std::string& name() const { return name_; }
    double unitPrice() const { return unitPrice_; }
    int quantity() const { return quantity_; }
    double subtotal() const { return unitPrice_ * quantity_; }

private:
    int productId_;
    std::string name_;
    double unitPrice_;
    int quantity_;
};

class Cart {
public:
    explicit Cart(int customerId = 0) : customerId_(customerId) {}
    void addItem(const CartItem& item) { items_.push_back(item); }
    const std::vector<CartItem>& items() const { return items_; }
    int customerId() const { return customerId_; }
    bool empty() const { return items_.empty(); }
    double total() const {
        double sum = 0.0;
        for (const auto& item : items_) sum += item.subtotal();
        return sum;
    }

private:
    int customerId_;
    std::vector<CartItem> items_;
};

struct Warehouse {
    int id{};
    std::string name;
    std::string city;
    double latitude{};
    double longitude{};
    int capacity{};
};

struct Supplier {
    int id{};
    std::string name;
    std::string contact;
    double rating{};
    double reliability{};
};

struct SupplierQuote {
    Supplier supplier;
    double unitPrice{};
    int minimumOrderQuantity{1};
    int leadTimeDays{3};
    double score{};
};

struct InventoryRow {
    int productId{};
    std::string productName;
    int warehouseId{};
    std::string warehouseCity;
    int quantity{};
    int reserved{};
    int reorderPoint{};
    int safetyStock{};
};

struct Allocation {
    int warehouseId{};
    std::string warehouseCity;
    int quantity{};
    double routeDistanceKm{};
    double shippingCost{};
    double travelHours{};
    bool usedFallbackCity{false};
};

struct ProductAnalysis {
    int productId{};
    std::string productName;
    int currentStock{};   // Available (sellable) stock
    int physicalStock{};  // Total physical stock in warehouses
    double averageDailyDemand{};
    double weightedDailyDemand{};
    double trendPercent{};
    int leadTimeDays{};
    int safetyStock{};
    int reorderPoint{};
    double eoq{};
    int recommendedQuantity{};
    int riskScore{};
    std::string riskLevel;
    bool deadStock{};
    int daysSinceLastSale{};
    int healthScore{};
    std::string recommendation;
    std::string reason;
};

struct Recommendation {
    int productId{};
    std::string productName;
    std::string type;
    std::string riskLevel;
    int riskScore{};
    int suggestedQuantity{};
    std::string reason;
    double estimatedCost{};
    int preferredSupplierId{};
    std::string preferredSupplierName;
};

struct DashboardStats {
    int products{};
    int orders{};
    double nonCancelledOrderValue{};
    double collectedPayments{};
    int totalStock{};
    int lowStock{};
    int deadStock{};
    int criticalRisk{};
    int pendingPurchaseOrders{};
    int pendingReturns{};
};

struct ReviewRecord {
    std::string customerName;
    int rating{};
    std::string text;
    std::string createdAt;
};

// ---------------------------------------------------------------------------
// Payment Polymorphism & Factory
// ---------------------------------------------------------------------------
class Payment {
public:
    virtual ~Payment() = default;
    virtual std::string method() const = 0;
    virtual std::string initialStatus() const = 0;
    virtual bool processPayment(double amount) const = 0;
};

class UPIPayment : public Payment {
public:
    std::string method() const override { return "UPI"; }
    std::string initialStatus() const override { return "SUCCESS"; }
    bool processPayment(double amount) const override;
};

class CardPayment : public Payment {
public:
    std::string method() const override { return "CARD"; }
    std::string initialStatus() const override { return "SUCCESS"; }
    bool processPayment(double amount) const override;
};

class CODPayment : public Payment {
public:
    std::string method() const override { return "COD"; }
    std::string initialStatus() const override { return "PENDING"; }
    bool processPayment(double amount) const override;
};

class PaymentFactory {
public:
    static std::unique_ptr<Payment> create(const std::string& method);
};

// ---------------------------------------------------------------------------
// Core Application Services (src/services.cpp)
// ---------------------------------------------------------------------------
class NotificationService {
public:
    explicit NotificationService(Database& db) : db_(db) {}
    void notify(const std::string& level, const std::string& message, int userId = 0);
    void showRecent(const User& actor, int limit = 20) const;

private:
    Database& db_;
};

class AuthService {
public:
    explicit AuthService(Database& db) : db_(db) {}
    int registerCustomer(const std::string& name, const std::string& email, const std::string& password);
    std::unique_ptr<User> login(const std::string& email, const std::string& password);

private:
    Database& db_;
};

class ProductService {
public:
    explicit ProductService(Database& db) : db_(db) {}
    std::vector<Product> list(const std::string& keyword = "", int categoryId = 0,
                              double minPrice = 0, double maxPrice = 1.0e12,
                              const std::string& sortBy = "name", bool onlyAvailable = false) const;
    Product get(int productId) const;
    int add(const User& actor, const std::string& name, const std::string& description,
            int categoryId, double price);
    void updatePrice(const User& actor, int productId, double price);
    std::vector<std::pair<int, std::string>> categories() const;
    std::vector<ReviewRecord> reviews(int productId) const;
    void showDetailsAndReviews(int productId) const;

private:
    Database& db_;
};

class InventoryService {
public:
    InventoryService(Database& db, NotificationService& notifications)
        : db_(db), notifications_(notifications) {}

    int totalStock(int productId) const;
    int availableStock(int productId) const;
    int availableAt(int productId, int warehouseId) const;
    std::vector<InventoryRow> list(const std::string& keyword = "") const;
    std::vector<Warehouse> warehouses() const;
    std::vector<Supplier> suppliers() const;

    std::vector<int> salesByDay(int productId, int numberOfDays) const;
    int daysSinceLastSale(int productId) const;
    int primarySupplierLeadTime(int productId) const;
    std::vector<SupplierQuote> supplierQuotes(int productId) const;

    // Shared internal stock update helper; must be called inside an active Transaction.
    void adjustStockInTx(int productId, int warehouseId, int delta, const std::string& type,
                         const std::string& refType, int refId, const std::string& note);
    void applySaleAllocation(int productId, int warehouseId, int quantity, int orderId);
    void recordSaleHistory(int productId, int quantity, int orderId, double unitPrice);

    void adjustStock(const User& actor, int productId, int warehouseId, int delta,
                     const std::string& type, const std::string& note);
    void transferStock(const User& actor, int productId, int sourceWarehouseId,
                       int destinationWarehouseId, int quantity);
    void addWarehouse(const User& actor, const std::string& name, const std::string& city,
                      double latitude, double longitude, int capacity);
    void addSupplier(const User& actor, const std::string& name, const std::string& contact,
                     double rating, double reliability);
    void linkSupplierProduct(const User& actor, int supplierId, int productId,
                             double price, int moq, int leadTimeDays);
    void showRecentMovements(const User& actor, int limit = 50) const;

private:
    Database& db_;
    NotificationService& notifications_;
};

// ---------------------------------------------------------------------------
// Intelligence & Routing Engine (src/intelligence.cpp)
// ---------------------------------------------------------------------------
class WarehouseOptimizer {
public:
    explicit WarehouseOptimizer(Database& db) : db_(db) {}
    std::vector<Allocation> allocate(int productId, int quantity, const std::string& destinationCity) const;
    std::vector<std::pair<std::string, double>> shortestRoute(const std::string& fromCity,
                                                              const std::string& toCity) const;
    void addRoute(const User& actor, int fromWarehouseId, int toWarehouseId,
                  double distanceKm, double shippingCost, double travelHours, bool bidirectional = true);

private:
    Database& db_;
    double routeMetric(int fromWarehouseId, int toWarehouseId,
                       double* shippingCost = nullptr, double* travelHours = nullptr) const;
};

class IntelligenceEngine {
public:
    IntelligenceEngine(Database& db, InventoryService& inventory)
        : db_(db), inventory_(inventory) {}

    double movingAverage(const std::vector<int>& sales) const;
    double movingAverage(int productId, int days = 7) const;
    double weightedMovingAverage(const std::vector<int>& sales) const;
    double weightedMovingAverage(int productId, int days = 7) const;
    double demandTrendPercent(const std::vector<int>& sales, int windowDays = 7) const;
    double demandTrendPercent(int productId, int windowDays = 7) const;
    double calculateEOQ(double annualDemand, double orderingCost, double annualHoldingCost) const;
    double calculateSafetyStock(const std::vector<int>& dailySales, int leadTimeDays,
                                double serviceFactor = 1.65) const;
    int calculateReorderPoint(double averageDailyDemand, int leadTimeDays, int safetyStock) const;

    std::vector<SupplierQuote> rankSuppliers(int productId) const;
    ProductAnalysis analyzeProduct(int productId) const;
    std::vector<ProductAnalysis> analyzeAll() const;
    std::vector<Recommendation> recommendations(const std::vector<ProductAnalysis>& analyses) const;
    std::vector<Recommendation> recommendations() const;
    int overallInventoryHealthScore(const std::vector<ProductAnalysis>& analyses) const;
    int overallInventoryHealthScore() const;
    void printAnalysis(const ProductAnalysis& analysis) const;

private:
    Database& db_;
    InventoryService& inventory_;
};

// ---------------------------------------------------------------------------
// Commerce, Procurement, Returns & Dashboard (src/services.cpp)
// ---------------------------------------------------------------------------
class ECommerceService {
public:
    ECommerceService(Database& db, ProductService& products, InventoryService& inventory,
                     WarehouseOptimizer& optimizer, NotificationService& notifications)
        : db_(db), products_(products), inventory_(inventory),
          optimizer_(optimizer), notifications_(notifications) {}

    Cart getCart(int customerId) const;
    void addToCart(const User& actor, int productId, int quantity);
    void removeFromCart(const User& actor, int productId);
    void showCart(const User& actor) const;
    int checkout(const User& actor, const std::string& destinationCity, const Payment& payment);

    void showOrders(const User& actor) const;
    void showAllOrders(const User& actor) const;
    void showOrder(const User& actor, int orderId) const;
    void updateOrderStatus(const User& actor, int orderId, const std::string& newStatus);
    void cancelOrder(const User& actor, int orderId);

    void addWishlist(const User& actor, int productId);
    void removeWishlist(const User& actor, int productId);
    void showWishlist(const User& actor) const;
    void addReview(const User& actor, int productId, int rating, const std::string& text);

    int requestReturn(const User& actor, int orderItemId, int quantity, const std::string& reason);
    void showReturnsForCustomer(const User& actor) const;

private:
    Database& db_;
    ProductService& products_;
    InventoryService& inventory_;
    WarehouseOptimizer& optimizer_;
    NotificationService& notifications_;
};

class PurchaseOrderService {
public:
    PurchaseOrderService(Database& db, InventoryService& inventory,
                         IntelligenceEngine& intelligence, NotificationService& notifications)
        : db_(db), inventory_(inventory), intelligence_(intelligence), notifications_(notifications) {}

    int create(const User& actor, int supplierId, int productId, int warehouseId,
               int quantity, double unitPrice);
    int createFromRecommendation(const User& actor, const Recommendation& recommendation,
                                 int warehouseId = 0);
    void showAll(const User& actor) const;
    void showForSupplier(const User& actor) const;
    void confirmBySupplier(const User& actor, int purchaseOrderId);
    void receive(const User& actor, int purchaseOrderId);

private:
    Database& db_;
    InventoryService& inventory_;
    IntelligenceEngine& intelligence_;
    NotificationService& notifications_;
};

class ReturnService {
public:
    ReturnService(Database& db, InventoryService& inventory, NotificationService& notifications)
        : db_(db), inventory_(inventory), notifications_(notifications) {}

    void listPending(const User& actor) const;
    void process(const User& actor, int returnId, const std::string& condition);

private:
    Database& db_;
    InventoryService& inventory_;
    NotificationService& notifications_;
};

class DashboardService {
public:
    DashboardService(Database& db, IntelligenceEngine& intelligence)
        : db_(db), intelligence_(intelligence) {}

    DashboardStats stats(const User& actor) const;
    void print(const User& actor) const;
    void exportCsv(const User& actor, const std::string& path) const;
    void printSalesReport(const User& actor) const;

private:
    Database& db_;
    IntelligenceEngine& intelligence_;
};

void runApplication(Database& db);

} // namespace smartstock

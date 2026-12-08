#include "smartstock.hpp"

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <sstream>

using namespace smartstock;

namespace {

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error("TEST FAILED: " + message);
}

template <class F>
void expectValidationError(F&& fn, const std::string& message) {
    bool caught = false;
    try {
        fn();
    } catch (const ValidationError&) {
        caught = true;
    }
    require(caught, message);
}

void removeFileIfExists(const std::string& path) {
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

void removeDbFiles(const std::string& path) {
    removeFileIfExists(path);
    removeFileIfExists(path + "-wal");
    removeFileIfExists(path + "-shm");
    removeFileIfExists(path + ".bak");
}

} // namespace

int main() {
    const std::string dbPath = "smartstock_test.db";
    const std::string csvPath = "smartstock_test_report.csv";
    const std::string migratePath = "smartstock_migrate_test.db";
    removeDbFiles(dbPath);
    removeDbFiles(migratePath);
    removeFileIfExists(csvPath);

    try {
        Database db(dbPath);
        db.initializeSchema();
        db.seedDemoData();

        NotificationService notifications(db);
        AuthService auth(db);
        ProductService products(db);
        InventoryService inventory(db, notifications);
        WarehouseOptimizer optimizer(db);
        IntelligenceEngine engine(db, inventory);
        ECommerceService ecommerce(db, products, inventory, optimizer, notifications);
        PurchaseOrderService purchaseOrders(db, inventory, engine, notifications);
        ReturnService returns(db, inventory, notifications);
        DashboardService dashboard(db, engine);

        // 1. Intelligence formulas
        require(engine.calculateReorderPoint(7.0, 4, 10) == 38, "ROP formula should return 38");
        const double safety = engine.calculateSafetyStock({1, 3, 5}, 4, 1.65);
        require(safety > 5.3 && safety < 5.5, "Safety stock formula should match expected value");
        const double eoq = engine.calculateEOQ(1200, 100, 20);
        require(std::abs(eoq - std::sqrt(12000.0)) < 0.001, "EOQ formula should match sqrt(12000)");
        require(std::abs(engine.movingAverage({2, 4, 6}) - 4.0) < 0.001, "Moving average should return 4");
        require(std::abs(engine.weightedMovingAverage({1, 2, 3}) - 14.0 / 6.0) < 0.001,
                "Weighted moving average should weight latest values more");
        require(std::abs(engine.demandTrendPercent({2, 2, 3, 3}, 2) - 50.0) < 0.001,
                "Demand trend should compute 50% increase");

        // 2. Authentication, polymorphic User roles, and salted PBKDF2 password hashing
        auto admin = auth.login("admin@smartstock.local", "admin123");
        require(admin && admin->role() == "ADMIN", "Seeded admin can log in");
        auto customer = auth.login("customer@smartstock.local", "customer123");
        require(customer && customer->role() == "CUSTOMER", "Seeded customer can log in");
        auto supplier1 = auth.login("supplier1@smartstock.local", "supplier123");
        auto supplier2 = auth.login("supplier2@smartstock.local", "supplier123");
        require(supplier1 && supplier2 && supplier2->role() == "SUPPLIER" && supplier2->supplierId() == 2,
                "Seeded suppliers can log in with correct supplierId");
        require(!auth.login("customer@smartstock.local", "wrongpass"), "Wrong password must fail login");

        const int newCustId1 = auth.registerCustomer("Alice", "alice@test.local", "secret123");
        const int newCustId2 = auth.registerCustomer("Bob", "bob@test.local", "secret123");
        require(newCustId1 > 0 && newCustId2 > newCustId1, "Customer registration should succeed");
        expectValidationError([&] { auth.registerCustomer("Alice2", "alice@test.local", "secret123"); },
                              "Duplicate email registration must fail");
        {
            Statement hq(db.handle(), "SELECT password_hash FROM users WHERE user_id IN (?, ?) ORDER BY user_id;");
            hq.bind(1, newCustId1);
            hq.bind(2, newCustId2);
            require(hq.step(), "Read Alice hash");
            const std::string h1 = hq.text(0);
            require(hq.step(), "Read Bob hash");
            const std::string h2 = hq.text(0);
            require(h1.rfind("pbkdf2$", 0) == 0 && h2.rfind("pbkdf2$", 0) == 0,
                    "Passwords must use salted PBKDF2 format");
            require(h1 != h2, "Identical passwords must produce distinct salted hashes");
        }
        auto alice = auth.login("alice@test.local", "secret123");
        require(alice && alice->id() == newCustId1, "Newly registered customer can log in");

        // Legacy FNV-1a hash compatibility and automatic PBKDF2 upgrade on login
        {
            std::uint64_t fnv = 1469598103934665603ULL;
            for (unsigned char c : std::string("legacy123")) {
                fnv ^= c;
                fnv *= 1099511628211ULL;
            }
            std::ostringstream hexOut;
            hexOut << std::hex << fnv;
            Statement ins(db.handle(),
                          "INSERT INTO users(name, email, password_hash, role) "
                          "VALUES ('Legacy User', 'legacy@test.local', ?, 'CUSTOMER');");
            ins.bind(1, hexOut.str());
            ins.execute();

            auto leg = auth.login("legacy@test.local", "legacy123");
            require(leg && leg->role() == "CUSTOMER", "Legacy password hash can still authenticate");
            Statement chk(db.handle(), "SELECT password_hash FROM users WHERE email = 'legacy@test.local';");
            require(chk.step() && chk.text(0).rfind("pbkdf2$", 0) == 0,
                    "Successful login automatically upgrades legacy hash to PBKDF2");
        }

        // 3. Payment polymorphism & factory
        auto upiPay = PaymentFactory::create("UPI");
        auto cardPay = PaymentFactory::create("CARD");
        auto codPay = PaymentFactory::create("COD");
        require(upiPay->method() == "UPI" && upiPay->initialStatus() == "SUCCESS", "UPI defaults to SUCCESS");
        require(cardPay->method() == "CARD" && cardPay->initialStatus() == "SUCCESS", "CARD defaults to SUCCESS");
        require(codPay->method() == "COD" && codPay->initialStatus() == "PENDING", "COD defaults to PENDING");
        expectValidationError([] { (void)PaymentFactory::create("CRYPTO"); },
                              "PaymentFactory must reject unknown payment methods");

        // 4. Service-level authorization boundaries (Bug #7)
        expectValidationError([&] { inventory.adjustStock(*customer, 1, 1, 1, "ADJUSTMENT", "unauth"); },
                              "Customer cannot call adjustStock");
        expectValidationError([&] { inventory.transferStock(*customer, 2, 1, 2, 1); },
                              "Customer cannot call transferStock");
        expectValidationError([&] { purchaseOrders.create(*customer, 2, 1, 1, 10, 585.0); },
                              "Customer cannot create purchase orders");
        expectValidationError([&] { ecommerce.updateOrderStatus(*customer, 1, "DELIVERED"); },
                              "Customer cannot update order shipping status");
        expectValidationError([&] { dashboard.exportCsv(*customer, csvPath); },
                              "Customer cannot export admin CSV");

        // 5. Inventory validation, coordinate checks (Bug #5), and transfers
        require(inventory.totalStock(1) == 8, "Seeded mouse stock totals 8");
        const int beforeMouse = inventory.totalStock(1);
        expectValidationError([&] { inventory.adjustStock(*admin, 1, 1, -999, "ADJUSTMENT", "neg test"); },
                              "Inventory must reject negative stock updates");
        require(inventory.totalStock(1) == beforeMouse, "Failed stock update must roll back cleanly");

        const int beforeKeyboard = inventory.totalStock(2);
        inventory.transferStock(*admin, 2, 1, 3, 2);
        require(inventory.totalStock(2) == beforeKeyboard, "Warehouse transfer must preserve global stock");

        expectValidationError([&] { inventory.addWarehouse(*admin, "BadLat", "BadCity1", 1000.0, 73.0, 100); },
                              "Invalid latitude > 90 must be rejected");
        expectValidationError([&] { inventory.addWarehouse(*admin, "BadLon", "BadCity2", 18.5, -200.0, 100); },
                              "Invalid longitude < -180 must be rejected");
        expectValidationError([&] {
            inventory.addWarehouse(*admin, "NaNWh", "BadCity3", std::numeric_limits<double>::quiet_NaN(), 73.0, 100);
        }, "NaN coordinates must be rejected");

        // 6. Intelligence recommendations, supplier ranking, and Dijkstra routing
        const auto quotes = engine.rankSuppliers(1);
        require(quotes.size() == 3 && quotes.front().supplier.id == 2,
                "Swift Supply should rank first for mouse");
        const auto speaker = engine.analyzeProduct(4);
        require(speaker.deadStock && speaker.recommendation == "CLEARANCE",
                "Slow-moving speaker seed should trigger dead-stock clearance");
        const auto mouse = engine.analyzeProduct(1);
        require(mouse.recommendation == "REORDER", "Low mouse stock should trigger reorder");
        require(!engine.recommendations().empty(), "Recommendations should be generated");
        const auto route = optimizer.shortestRoute("Pune", "Surat");
        require(route.size() >= 2 && route.front().first == "Pune" && route.back().first == "Surat",
                "Dijkstra route should connect Pune to Surat");

        // 7. Purchase order MOQ + Supplier confirmation before receipt (Bug #3)
        expectValidationError([&] { purchaseOrders.create(*admin, 2, 1, 1, 1, 585.0); },
                              "PO creation below supplier MOQ (5) must be rejected");
        const int beforeMousePo = inventory.totalStock(1);
        const int poId = purchaseOrders.create(*admin, 2, 1, 1, 5, 585.0);
        expectValidationError([&] { purchaseOrders.receive(*admin, poId); },
                              "Cannot receive PO before supplier confirms it (ORDERED)");
        expectValidationError([&] { purchaseOrders.confirmBySupplier(*supplier1, poId); },
                              "Supplier 1 cannot confirm Supplier 2's PO");
        purchaseOrders.confirmBySupplier(*supplier2, poId);
        purchaseOrders.receive(*admin, poId);
        require(inventory.totalStock(1) == beforeMousePo + 5, "Confirmed PO receipt must replenish stock");
        expectValidationError([&] { purchaseOrders.receive(*admin, poId); },
                              "Already-received PO cannot be received twice");
        require(inventory.totalStock(1) == beforeMousePo + 5, "Second receipt must not change stock");

        // 8. E-Commerce checkout, verified reviews (Bug #4), transitions, and returns (Bugs #2, #9)
        expectValidationError([&] { ecommerce.addReview(*customer, 5, 5, "Never bought it"); },
                              "Non-purchaser review must be rejected");

        const int beforeKeyboardBuy = inventory.totalStock(2);
        ecommerce.addToCart(*customer, 2, 1);
        const int codOrderId = ecommerce.checkout(*customer, "Pune", *codPay);
        require(codOrderId > 0, "Checkout should return order ID");
        require(inventory.totalStock(2) == beforeKeyboardBuy - 1, "Checkout should decrement stock");
        {
            Statement sh(db.handle(), "SELECT unit_price FROM sales_history WHERE order_id = ?;");
            sh.bind(1, codOrderId);
            require(sh.step() && sh.real(0) > 0.0, "sales_history must persist unit_price");
        }

        // Purchaser can now write a verified review
        ecommerce.addReview(*customer, 2, 5, "Great keyboard!");
        require(products.reviews(2).size() == 1, "Verified purchaser review should save");

        int orderItemId = 0;
        {
            Statement oi(db.handle(), "SELECT order_item_id FROM order_items WHERE order_id = ? LIMIT 1;");
            oi.bind(1, codOrderId);
            require(oi.step(), "Order item should exist");
            orderItemId = oi.integer(0);
        }

        // Return before DELIVERED must be rejected (Bug #2)
        expectValidationError([&] { ecommerce.requestReturn(*customer, orderItemId, 1, "Too early"); },
                              "Cannot request return while order is CONFIRMED");

        // Move order CONFIRMED -> SHIPPED -> DELIVERED; check backward transition blocked
        ecommerce.updateOrderStatus(*admin, codOrderId, "SHIPPED");
        ecommerce.updateOrderStatus(*admin, codOrderId, "DELIVERED");
        expectValidationError([&] { ecommerce.updateOrderStatus(*admin, codOrderId, "CONFIRMED"); },
                              "Delivered order cannot move backward to CONFIRMED");
        {
            Statement ps(db.handle(), "SELECT status FROM payments WHERE order_id = ?;");
            ps.bind(1, codOrderId);
            require(ps.step() && ps.text(0) == "SUCCESS", "Delivered COD order marks payment SUCCESS");
        }

        // Return quantity overflow rejected; valid return + atomic restock works
        expectValidationError([&] { ecommerce.requestReturn(*customer, orderItemId, 2, "Too many"); },
                              "Return quantity exceeding purchased amount must fail");
        const int returnId = ecommerce.requestReturn(*customer, orderItemId, 1, "Changed mind");
        returns.process(*admin, returnId, "NEW");
        require(inventory.totalStock(2) == beforeKeyboardBuy, "NEW return should restore stock atomically");
        expectValidationError([&] { returns.process(*admin, returnId, "NEW"); },
                              "Already-processed return cannot be processed twice");

        // 9. UPI checkout + normal order cancellation (restores stock + refunds payment)
        ecommerce.addToCart(*customer, 6, 1);
        const int beforeHub = inventory.totalStock(6);
        const int upiOrderId = ecommerce.checkout(*customer, "Mumbai", *upiPay);
        require(inventory.totalStock(6) == beforeHub - 1, "UPI checkout reduces stock");
        ecommerce.cancelOrder(*customer, upiOrderId);
        require(inventory.totalStock(6) == beforeHub, "Order cancellation restores stock");
        {
            Statement ps(db.handle(), "SELECT status FROM payments WHERE order_id = ?;");
            ps.bind(1, upiOrderId);
            require(ps.step() && ps.text(0) == "REFUNDED", "Cancelled UPI payment marked REFUNDED");
        }

        // 10. Order cancellation capacity overflow regression test (Bug #1)
        inventory.addWarehouse(*admin, "Tiny Test Warehouse", "Testville", 10.0, 20.0, 1);
        int tinyId = 0;
        for (const auto& w : inventory.warehouses()) {
            if (w.city == "Testville") tinyId = w.id;
        }
        require(tinyId > 0, "Tiny warehouse created");
        const int testProdId = products.add(*admin, "Tiny Item", "Capacity test item", 2, 100.0);
        inventory.adjustStock(*admin, testProdId, tinyId, 1, "PURCHASE", "Single unit");
        expectValidationError([&] { inventory.adjustStock(*admin, testProdId, tinyId, 1, "ADJUSTMENT", "overflow"); },
                              "Warehouse capacity limit must block overflow");

        ecommerce.addToCart(*alice, testProdId, 1);
        const int tinyOrderId = ecommerce.checkout(*alice, "Testville", *cardPay);
        // Fill the single slot in Testville with another product
        inventory.adjustStock(*admin, 1, tinyId, 1, "ADJUSTMENT", "Fill tiny warehouse");
        expectValidationError([&] { ecommerce.cancelOrder(*alice, tinyOrderId); },
                              "Cancelling an order must reject if warehouse is already at full capacity");
        {
            Statement whQty(db.handle(), "SELECT COALESCE(SUM(quantity), 0) FROM inventory WHERE warehouse_id = ?;");
            whQty.bind(1, tinyId);
            require(whQty.step() && whQty.integer(0) == 1,
                    "Warehouse stock must never exceed capacity after failed cancellation");
        }

        // 11. CSV escaping & formula injection safety
        const int csvProdId = products.add(*admin, "=CMD(\"Quote\")", "Has\nnewline", 1, 50.0);
        inventory.adjustStock(*admin, csvProdId, 1, 2, "PURCHASE", "CSV test");
        dashboard.exportCsv(*admin, csvPath);
        {
            std::ifstream csv(csvPath);
            std::stringstream buf;
            buf << csv.rdbuf();
            const std::string content = buf.str();
            require(content.find("\"'=CMD(\"\"Quote\"\")\"") != std::string::npos,
                    "CSV export must neutralize formula prefixes and escape double quotes");
        }

        // 12. Dashboard stats & schema migration backup test
        const auto stats = dashboard.stats(*admin);
        require(stats.products >= 6 && stats.collectedPayments > 0.0,
                "Dashboard stats should aggregate products and collected payments");

        {
            // Simulate a legacy v0 database missing unit_price on sales_history
            Database legacy(migratePath);
            legacy.exec("CREATE TABLE users(user_id INTEGER PRIMARY KEY, name TEXT, email TEXT UNIQUE, "
                        "password_hash TEXT, role TEXT, supplier_id INTEGER);"
                        "CREATE TABLE products(product_id INTEGER PRIMARY KEY, name TEXT, price REAL);"
                        "CREATE TABLE carts(cart_id INTEGER PRIMARY KEY, customer_id INTEGER, status TEXT);"
                        "CREATE TABLE sales_history(sale_id INTEGER PRIMARY KEY, product_id INTEGER, "
                        "order_id INTEGER, quantity INTEGER, sold_at TEXT);");
            legacy.initializeSchema();
            require(std::filesystem::exists(migratePath + ".bak"),
                    "Schema migration must back up an existing v0 database");
            Statement cols(legacy.handle(), "PRAGMA table_info(sales_history);");
            bool foundUnitPrice = false;
            while (cols.step()) {
                if (cols.text(1) == "unit_price") foundUnitPrice = true;
            }
            require(foundUnitPrice, "Schema migration must add unit_price column safely");
        }

        std::cout << "All SmartStock++ tests passed.\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << "\n";
        removeDbFiles(dbPath);
        removeDbFiles(migratePath);
        removeFileIfExists(csvPath);
        return 1;
    }

    removeDbFiles(dbPath);
    removeDbFiles(migratePath);
    removeFileIfExists(csvPath);
    return 0;
}

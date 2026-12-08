#include "smartstock.hpp"

#include <cmath>
#include <exception>
#include <iomanip>
#include <iostream>
#include <limits>
#include <string>

using namespace smartstock;

namespace {

struct InputEnded : std::exception {};

std::string ask(const std::string& prompt) {
    std::cout << prompt << std::flush;
    std::string value;
    if (!std::getline(std::cin, value)) throw InputEnded{};
    return value;
}

int askInt(const std::string& prompt,
           int minValue = std::numeric_limits<int>::min(),
           int maxValue = std::numeric_limits<int>::max()) {
    while (true) {
        const std::string raw = trim(ask(prompt));
        try {
            size_t consumed = 0;
            const long long value = std::stoll(raw, &consumed);
            if (raw.empty() || consumed != raw.size() || value < minValue || value > maxValue) {
                throw std::invalid_argument("range");
            }
            return static_cast<int>(value);
        } catch (const InputEnded&) {
            throw;
        } catch (...) {
            std::cout << "Please enter a valid integer";
            if (minValue != std::numeric_limits<int>::min() || maxValue != std::numeric_limits<int>::max()) {
                std::cout << " between " << minValue << " and " << maxValue;
            }
            std::cout << ".\n";
        }
    }
}

double askDouble(const std::string& prompt,
                 double minValue = 0.0,
                 double maxValue = std::numeric_limits<double>::infinity()) {
    while (true) {
        const std::string raw = trim(ask(prompt));
        try {
            size_t consumed = 0;
            const double value = std::stod(raw, &consumed);
            if (raw.empty() || consumed != raw.size() || !std::isfinite(value) ||
                value < minValue || value > maxValue) {
                throw std::invalid_argument("range");
            }
            return value;
        } catch (const InputEnded&) {
            throw;
        } catch (...) {
            std::cout << "Please enter a valid finite number >= " << minValue;
            if (std::isfinite(maxValue)) std::cout << " and <= " << maxValue;
            std::cout << ".\n";
        }
    }
}

void pause() {
    std::cout << "\nPress Enter to continue..." << std::flush;
    std::string unused;
    if (!std::getline(std::cin, unused)) throw InputEnded{};
}

void showProducts(const ProductService& products, const std::string& keyword = "", int category = 0,
                  double minPrice = 0.0, double maxPrice = 1.0e12,
                  const std::string& sort = "name", bool onlyAvailable = false) {
    const auto rows = products.list(keyword, category, minPrice, maxPrice, sort, onlyAvailable);
    std::cout << "\nProducts\n"
              << "ID   Product                         Category            Price          Stock  Rating\n";
    for (const auto& p : rows) {
        std::cout << std::left << std::setw(5) << p.id
                  << std::setw(32) << p.name
                  << std::setw(20) << p.category
                  << std::setw(15) << money(p.price)
                  << std::setw(7) << p.stock
                  << std::fixed << std::setprecision(1) << p.averageRating << "\n";
    }
    if (rows.empty()) std::cout << "No matching products.\n";
}

void showInventory(const InventoryService& inventory, const std::string& keyword = "") {
    std::cout << "\nInventory by warehouse\n"
              << "Prod  Product                         Warehouse      City       Qty   Reserved  Reorder  Safety\n";
    for (const auto& r : inventory.list(keyword)) {
        std::cout << std::left << std::setw(6) << r.productId
                  << std::setw(32) << r.productName
                  << std::setw(15) << ("#" + std::to_string(r.warehouseId))
                  << std::setw(11) << r.warehouseCity
                  << std::setw(6) << r.quantity
                  << std::setw(10) << r.reserved
                  << std::setw(9) << r.reorderPoint
                  << r.safetyStock << "\n";
    }
}

void showSuppliers(const InventoryService& inventory) {
    std::cout << "\nSuppliers\nID   Name                         Rating  Reliability  Contact\n";
    for (const auto& s : inventory.suppliers()) {
        std::cout << std::left << std::setw(5) << s.id
                  << std::setw(29) << s.name
                  << std::setw(8) << s.rating
                  << std::setw(13) << s.reliability
                  << s.contact << "\n";
    }
}

void showWarehouses(const InventoryService& inventory) {
    std::cout << "\nWarehouses\nID   Name                         City              Capacity\n";
    for (const auto& w : inventory.warehouses()) {
        std::cout << std::left << std::setw(5) << w.id
                  << std::setw(29) << w.name
                  << std::setw(18) << w.city
                  << w.capacity << "\n";
    }
}

void customerMenu(const User& user, ProductService& products, ECommerceService& ecommerce,
                  IntelligenceEngine& intelligence) {
    while (true) {
        std::cout << "\n========== CUSTOMER: " << user.name() << " ==========\n"
                  << "1. Browse products\n"
                  << "2. Search / filter / sort products\n"
                  << "3. View product details and ratings\n"
                  << "4. Add product to cart\n"
                  << "5. Remove item from cart\n"
                  << "6. View cart\n"
                  << "7. Checkout\n"
                  << "8. Order history\n"
                  << "9. View order details\n"
                  << "10. Cancel order\n"
                  << "11. Wishlist (add / remove / view)\n"
                  << "12. Write a product review\n"
                  << "13. Request a return\n"
                  << "14. View my returns\n"
                  << "15. Analyze product inventory (read-only)\n"
                  << "0. Logout\n";

        const int choice = askInt("Choose: ", 0, 15);
        try {
            switch (choice) {
            case 0:
                return;
            case 1:
                showProducts(products);
                break;
            case 2: {
                const std::string key = ask("Keyword (blank for all): ");
                for (const auto& c : products.categories()) {
                    std::cout << c.first << ". " << c.second << "\n";
                }
                const int cat = askInt("Category ID (0 for all): ", 0);
                const double minPrice = askDouble("Minimum price: ", 0.0);
                const double maxPrice = askDouble("Maximum price: ", minPrice);
                const std::string sort = ask("Sort by name/price/price_desc/rating/stock: ");
                showProducts(products, key, cat, minPrice, maxPrice, sort.empty() ? "name" : sort, true);
                break;
            }
            case 3: {
                showProducts(products);
                products.showDetailsAndReviews(askInt("Product ID: ", 1));
                break;
            }
            case 4: {
                showProducts(products);
                const int id = askInt("Product ID: ", 1);
                const int qty = askInt("Quantity: ", 1);
                ecommerce.addToCart(user, id, qty);
                std::cout << "Added to cart.\n";
                break;
            }
            case 5: {
                ecommerce.showCart(user);
                const int id = askInt("Product ID to remove: ", 1);
                ecommerce.removeFromCart(user, id);
                std::cout << "Cart updated.\n";
                break;
            }
            case 6:
                ecommerce.showCart(user);
                break;
            case 7: {
                ecommerce.showCart(user);
                const std::string city = ask("Delivery city (e.g. Pune/Mumbai/Nashik/Surat): ");
                std::cout << "Payment: 1. UPI  2. Card  3. Cash on Delivery\n";
                const int p = askInt("Select: ", 1, 3);
                const std::string method = (p == 1 ? "UPI" : p == 2 ? "CARD" : "COD");
                auto payment = PaymentFactory::create(method);
                const int orderId = ecommerce.checkout(user, city, *payment);
                std::cout << "Order placed successfully. Order ID: " << orderId << "\n";
                break;
            }
            case 8:
                ecommerce.showOrders(user);
                break;
            case 9:
                ecommerce.showOrder(user, askInt("Order ID: ", 1));
                break;
            case 10:
                ecommerce.cancelOrder(user, askInt("Order ID to cancel (PLACED/CONFIRMED): ", 1));
                std::cout << "Order cancelled and stock restored.\n";
                break;
            case 11: {
                std::cout << "1. Add product  2. Remove product  3. View wishlist\n";
                const int w = askInt("Choose: ", 1, 3);
                if (w == 1) {
                    showProducts(products);
                    ecommerce.addWishlist(user, askInt("Product ID: ", 1));
                } else if (w == 2) {
                    ecommerce.showWishlist(user);
                    ecommerce.removeWishlist(user, askInt("Product ID: ", 1));
                    std::cout << "Removed from wishlist.\n";
                } else {
                    ecommerce.showWishlist(user);
                }
                break;
            }
            case 12: {
                showProducts(products);
                const int id = askInt("Product ID: ", 1);
                const int rating = askInt("Rating (1-5): ", 1, 5);
                ecommerce.addReview(user, id, rating, ask("Review text: "));
                std::cout << "Review saved.\n";
                break;
            }
            case 13: {
                ecommerce.showOrders(user);
                const int item = askInt("Order-item ID (shown in View order details): ", 1);
                const int qty = askInt("Return quantity: ", 1);
                const int ret = ecommerce.requestReturn(user, item, qty, ask("Reason for return: "));
                std::cout << "Return request created: #" << ret << "\n";
                break;
            }
            case 14:
                ecommerce.showReturnsForCustomer(user);
                break;
            case 15: {
                showProducts(products);
                const int pid = askInt("Product ID: ", 1);
                intelligence.printAnalysis(intelligence.analyzeProduct(pid));
                break;
            }
            }
        } catch (const InputEnded&) {
            throw;
        } catch (const std::exception& e) {
            std::cout << "\nError: " << e.what() << "\n";
        }
        pause();
    }
}

void adminMenu(const User& user, ProductService& products, InventoryService& inventory,
               ECommerceService& ecommerce, IntelligenceEngine& intelligence,
               PurchaseOrderService& purchaseOrders, ReturnService& returns,
               DashboardService& dashboard, NotificationService& notifications,
               WarehouseOptimizer& optimizer) {
    while (true) {
        std::cout << "\n========== ADMIN: " << user.name() << " ==========\n"
                  << "1. Dashboard and recommendations\n"
                  << "2. Product catalogue\n"
                  << "3. Inventory by warehouse\n"
                  << "4. Analyze one product\n"
                  << "5. Recommendations / create PO from recommendation\n"
                  << "6. Rank suppliers for a product\n"
                  << "7. Create manual purchase order\n"
                  << "8. View purchase orders\n"
                  << "9. Receive confirmed purchase order\n"
                  << "10. Transfer stock between warehouses\n"
                  << "11. Adjust stock (purchase / damage / adjustment)\n"
                  << "12. Add product\n"
                  << "13. Update product price\n"
                  << "14. Add warehouse\n"
                  << "15. Add supplier\n"
                  << "16. Link supplier to product\n"
                  << "17. View pending returns\n"
                  << "18. Process return inspection\n"
                  << "19. Find shortest warehouse route (Dijkstra)\n"
                  << "20. Notifications\n"
                  << "21. 30-day sales report\n"
                  << "22. Export intelligence CSV\n"
                  << "23. Update order shipping status\n"
                  << "24. View stock movement history\n"
                  << "25. Add / update warehouse route\n"
                  << "0. Logout\n";

        const int choice = askInt("Choose: ", 0, 25);
        try {
            switch (choice) {
            case 0:
                return;
            case 1:
                dashboard.print(user);
                break;
            case 2:
                showProducts(products);
                break;
            case 3:
                showInventory(inventory);
                break;
            case 4:
                showProducts(products);
                intelligence.printAnalysis(intelligence.analyzeProduct(askInt("Product ID: ", 1)));
                break;
            case 5: {
                const auto recs = intelligence.recommendations();
                if (recs.empty()) {
                    std::cout << "No recommendations.\n";
                    break;
                }
                for (size_t i = 0; i < recs.size(); ++i) {
                    const auto& r = recs[i];
                    std::cout << i + 1 << ". " << r.productName << " | " << r.type
                              << " | risk " << r.riskLevel << " (" << r.riskScore << ")"
                              << " | qty " << r.suggestedQuantity << " | " << r.reason
                              << " | supplier "
                              << (r.preferredSupplierName.empty() ? "N/A" : r.preferredSupplierName)
                              << "\n";
                }
                const int pick = askInt("Create PO from recommendation number (0 cancels): ",
                                        0, static_cast<int>(recs.size()));
                if (pick > 0) {
                    showWarehouses(inventory);
                    const int wid = askInt("Destination warehouse ID (0 = default): ", 0);
                    const int po = purchaseOrders.createFromRecommendation(
                        user, recs[static_cast<size_t>(pick - 1)], wid);
                    std::cout << "Purchase order created: #" << po << "\n";
                }
                break;
            }
            case 6: {
                showProducts(products);
                const auto ranks = intelligence.rankSuppliers(askInt("Product ID: ", 1));
                if (ranks.empty()) std::cout << "No linked suppliers.\n";
                for (size_t i = 0; i < ranks.size(); ++i) {
                    const auto& q = ranks[i];
                    std::cout << i + 1 << ". " << q.supplier.name
                              << " | cost " << money(q.unitPrice)
                              << " | MOQ " << q.minimumOrderQuantity
                              << " | lead " << q.leadTimeDays << " days"
                              << " | rating " << q.supplier.rating
                              << " | reliability " << q.supplier.reliability
                              << " | score " << std::fixed << std::setprecision(1) << q.score << "\n";
                }
                break;
            }
            case 7: {
                showSuppliers(inventory);
                const int sid = askInt("Supplier ID: ", 1);
                showProducts(products);
                const int pid = askInt("Product ID: ", 1);
                showWarehouses(inventory);
                const int wid = askInt("Warehouse ID: ", 1);
                const int qty = askInt("Quantity: ", 1);
                const double price = askDouble("Unit purchase price: ", 0.0);
                const int po = purchaseOrders.create(user, sid, pid, wid, qty, price);
                std::cout << "Created purchase order #" << po << "\n";
                break;
            }
            case 8:
                purchaseOrders.showAll(user);
                break;
            case 9:
                purchaseOrders.showAll(user);
                purchaseOrders.receive(user, askInt("Purchase order ID to receive (must be ORDERED): ", 1));
                std::cout << "Purchase order received and stock replenished.\n";
                break;
            case 10: {
                showProducts(products);
                const int pid = askInt("Product ID: ", 1);
                showWarehouses(inventory);
                const int from = askInt("Source warehouse ID: ", 1);
                const int to = askInt("Destination warehouse ID: ", 1);
                const int qty = askInt("Transfer quantity: ", 1);
                inventory.transferStock(user, pid, from, to, qty);
                std::cout << "Stock transferred.\n";
                break;
            }
            case 11: {
                showInventory(inventory);
                const int pid = askInt("Product ID: ", 1);
                showWarehouses(inventory);
                const int wid = askInt("Warehouse ID: ", 1);
                const int delta = askInt("Signed quantity change (+ add, - remove): ");
                const std::string type = ask("Type (PURCHASE/DAMAGE/ADJUSTMENT): ");
                if (type != "PURCHASE" && type != "DAMAGE" && type != "ADJUSTMENT") {
                    throw ValidationError("Choose PURCHASE, DAMAGE, or ADJUSTMENT.");
                }
                inventory.adjustStock(user, pid, wid, delta, type, ask("Note: "));
                std::cout << "Inventory updated.\n";
                break;
            }
            case 12: {
                for (const auto& c : products.categories()) {
                    std::cout << c.first << ". " << c.second << "\n";
                }
                const std::string name = ask("Product name: ");
                const std::string desc = ask("Description: ");
                const int cat = askInt("Category ID: ", 1);
                const double price = askDouble("Selling price: ", 0.0);
                const int id = products.add(user, name, desc, cat, price);
                showWarehouses(inventory);
                const int wid = askInt("Initial-stock warehouse ID: ", 1);
                const int qty = askInt("Initial stock quantity: ", 0);
                if (qty > 0) {
                    inventory.adjustStock(user, id, wid, qty, "PURCHASE", "Initial stock for new product");
                }
                std::cout << "Product created with ID " << id << "\n";
                break;
            }
            case 13: {
                showProducts(products);
                const int pid = askInt("Product ID: ", 1);
                const double price = askDouble("New selling price: ", 0.0);
                products.updatePrice(user, pid, price);
                std::cout << "Price updated.\n";
                break;
            }
            case 14: {
                const std::string name = ask("Warehouse name: ");
                const std::string city = ask("City: ");
                const double lat = askDouble("Latitude (-90 to 90): ", -90.0, 90.0);
                const double lon = askDouble("Longitude (-180 to 180): ", -180.0, 180.0);
                const int cap = askInt("Capacity: ", 0);
                inventory.addWarehouse(user, name, city, lat, lon, cap);
                showWarehouses(inventory);
                break;
            }
            case 15: {
                const std::string name = ask("Supplier name: ");
                const std::string contact = ask("Contact: ");
                const double rating = askDouble("Rating (0-5): ", 0.0, 5.0);
                const double reliability = askDouble("Reliability score (0-100): ", 0.0, 100.0);
                inventory.addSupplier(user, name, contact, rating, reliability);
                showSuppliers(inventory);
                break;
            }
            case 16: {
                showSuppliers(inventory);
                const int sid = askInt("Supplier ID: ", 1);
                showProducts(products);
                const int pid = askInt("Product ID: ", 1);
                const double cost = askDouble("Unit purchase price: ", 0.0);
                const int moq = askInt("Minimum order quantity: ", 1);
                const int lead = askInt("Lead time in days: ", 0);
                inventory.linkSupplierProduct(user, sid, pid, cost, moq, lead);
                std::cout << "Supplier linked to product.\n";
                break;
            }
            case 17:
                returns.listPending(user);
                break;
            case 18: {
                returns.listPending(user);
                const int rid = askInt("Return ID: ", 1);
                std::cout << "Condition: NEW / OPEN_BOX / DAMAGED / DEFECTIVE / REPAIRABLE / UNSELLABLE\n";
                returns.process(user, rid, ask("Inspected condition: "));
                std::cout << "Return processed.\n";
                break;
            }
            case 19: {
                showWarehouses(inventory);
                const std::string from = ask("From city: ");
                const std::string to = ask("To city: ");
                const auto path = optimizer.shortestRoute(from, to);
                std::cout << "Shortest-distance route:\n";
                for (const auto& [city, dist] : path) {
                    std::cout << "  " << city << " (cumulative " << dist << " km)\n";
                }
                break;
            }
            case 20:
                notifications.showRecent(user, 30);
                break;
            case 21:
                dashboard.printSalesReport(user);
                break;
            case 22:
                dashboard.exportCsv(user, ask("CSV path (e.g. inventory_report.csv): "));
                break;
            case 23: {
                ecommerce.showAllOrders(user);
                const int oid = askInt("Order ID: ", 1);
                const std::string status = ask("New status (CONFIRMED/PROCESSING/SHIPPED/DELIVERED): ");
                ecommerce.updateOrderStatus(user, oid, status);
                std::cout << "Order status updated.\n";
                break;
            }
            case 24:
                inventory.showRecentMovements(user, 50);
                break;
            case 25: {
                showWarehouses(inventory);
                const int from = askInt("From warehouse ID: ", 1);
                const int to = askInt("To warehouse ID: ", 1);
                const double dist = askDouble("Distance in km: ", 0.0);
                const double cost = askDouble("Shipping cost: ", 0.0);
                const double hours = askDouble("Travel hours: ", 0.0);
                optimizer.addRoute(user, from, to, dist, cost, hours, true);
                std::cout << "Bidirectional route added/updated.\n";
                break;
            }
            }
        } catch (const InputEnded&) {
            throw;
        } catch (const std::exception& e) {
            std::cout << "\nError: " << e.what() << "\n";
        }
        pause();
    }
}

void supplierMenu(const User& user, PurchaseOrderService& purchaseOrders) {
    while (true) {
        std::cout << "\n========== SUPPLIER: " << user.name() << " ==========\n"
                  << "1. View my purchase orders\n"
                  << "2. Confirm an approved purchase order\n"
                  << "0. Logout\n";
        const int choice = askInt("Choose: ", 0, 2);
        try {
            if (choice == 0) return;
            if (choice == 1) {
                purchaseOrders.showForSupplier(user);
            } else {
                purchaseOrders.showForSupplier(user);
                purchaseOrders.confirmBySupplier(user, askInt("Purchase order ID: ", 1));
                std::cout << "Purchase order confirmed (ORDERED).\n";
            }
        } catch (const InputEnded&) {
            throw;
        } catch (const std::exception& e) {
            std::cout << "\nError: " << e.what() << "\n";
        }
        pause();
    }
}

} // namespace

void smartstock::runApplication(Database& db) {
    NotificationService notifications(db);
    AuthService auth(db);
    ProductService products(db);
    InventoryService inventory(db, notifications);
    WarehouseOptimizer optimizer(db);
    IntelligenceEngine intelligence(db, inventory);
    ECommerceService ecommerce(db, products, inventory, optimizer, notifications);
    PurchaseOrderService purchaseOrders(db, inventory, intelligence, notifications);
    ReturnService returns(db, inventory, notifications);
    DashboardService dashboard(db, intelligence);

    std::cout << "\nSMARTSTOCK++ | Intelligent E-Commerce & Inventory Optimization\n"
              << "Academic terminal application (payments and carrier routes are simulated).\n";

    try {
        while (true) {
            std::cout << "\n1. Login\n2. Register customer\n0. Exit\n";
            const int choice = askInt("Choose: ", 0, 2);
            try {
                if (choice == 0) break;
                if (choice == 2) {
                    const std::string name = ask("Name: ");
                    const std::string email = ask("Email: ");
                    const std::string password = ask("Password (minimum 6 chars): ");
                    const int id = auth.registerCustomer(name, email, password);
                    std::cout << "Customer created. User ID: " << id << ". Please log in.\n";
                    continue;
                }

                const std::string email = ask("Email: ");
                const std::string password = ask("Password: ");
                std::unique_ptr<User> user = auth.login(email, password);
                if (!user) {
                    std::cout << "Invalid email or password.\n";
                    continue;
                }

                std::cout << "Welcome, " << user->name() << " | " << user->dashboardName()
                          << " | role=" << user->role() << "\n";

                if (user->role() == "ADMIN") {
                    adminMenu(*user, products, inventory, ecommerce, intelligence,
                              purchaseOrders, returns, dashboard, notifications, optimizer);
                } else if (user->role() == "CUSTOMER") {
                    customerMenu(*user, products, ecommerce, intelligence);
                } else if (user->role() == "SUPPLIER") {
                    supplierMenu(*user, purchaseOrders);
                } else {
                    std::cout << "Unsupported account role.\n";
                }
            } catch (const InputEnded&) {
                throw;
            } catch (const std::exception& e) {
                std::cout << "Error: " << e.what() << "\n";
            }
        }
    } catch (const InputEnded&) {
        std::cout << "\nInput stream closed.\n";
    }
    std::cout << "Goodbye.\n";
}

int main() {
    try {
        Database db("smartstock.db");
        db.initializeSchema();
        db.seedDemoData();
        runApplication(db);
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "Fatal error: " << e.what() << "\n";
        return 1;
    }
}

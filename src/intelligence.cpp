#include "smartstock.hpp"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <limits>
#include <numeric>
#include <optional>
#include <queue>
#include <unordered_map>

namespace smartstock {
namespace {

struct Edge {
    int to;
    double distance;
    double cost;
    double hours;
};

struct Geo {
    double lat;
    double lon;
};

std::optional<Geo> knownCity(const std::string& raw) {
    const std::string city = lower(trim(raw));
    if (city == "pune") return Geo{18.5204, 73.8567};
    if (city == "mumbai" || city == "bombay") return Geo{19.0760, 72.8777};
    if (city == "nashik") return Geo{19.9975, 73.7898};
    if (city == "surat") return Geo{21.1702, 72.8311};
    if (city == "ahmedabad") return Geo{23.0225, 72.5714};
    if (city == "delhi" || city == "new delhi") return Geo{28.6139, 77.2090};
    if (city == "bengaluru" || city == "bangalore") return Geo{12.9716, 77.5946};
    if (city == "hyderabad") return Geo{17.3850, 78.4867};
    if (city == "chennai") return Geo{13.0827, 80.2707};
    if (city == "kolkata") return Geo{22.5726, 88.3639};
    return std::nullopt;
}

double haversineKm(Geo a, Geo b) {
    constexpr double kPi = 3.14159265358979323846;
    constexpr double kEarthRadiusKm = 6371.0;
    const double lat1 = a.lat * kPi / 180.0;
    const double lat2 = b.lat * kPi / 180.0;
    const double dLat = (b.lat - a.lat) * kPi / 180.0;
    const double dLon = (b.lon - a.lon) * kPi / 180.0;
    const double h = std::sin(dLat / 2.0) * std::sin(dLat / 2.0) +
                     std::cos(lat1) * std::cos(lat2) * std::sin(dLon / 2.0) * std::sin(dLon / 2.0);
    return kEarthRadiusKm * 2.0 * std::asin(std::sqrt(std::min(1.0, h)));
}

std::vector<Warehouse> loadWarehouses(Database& db) {
    Statement s(db.handle(),
                "SELECT warehouse_id, name, city, latitude, longitude, capacity FROM warehouses ORDER BY warehouse_id;");
    std::vector<Warehouse> out;
    while (s.step()) {
        out.push_back({s.integer(0), s.text(1), s.text(2), s.real(3), s.real(4), s.integer(5)});
    }
    return out;
}

using Graph = std::unordered_map<int, std::vector<Edge>>;

Graph loadRouteGraph(Database& db) {
    Graph graph;
    Statement s(db.handle(),
                "SELECT from_warehouse_id, to_warehouse_id, distance_km, shipping_cost, travel_hours "
                "FROM warehouse_routes;");
    while (s.step()) {
        graph[s.integer(0)].push_back({s.integer(1), s.real(2), s.real(3), s.real(4)});
    }
    return graph;
}

bool runDijkstra(const Graph& graph, const std::vector<Warehouse>& warehouses, int fromId, int toId,
                 std::unordered_map<int, double>& dist, std::unordered_map<int, int>& prev) {
    const double inf = std::numeric_limits<double>::infinity();
    dist.clear();
    prev.clear();
    for (const auto& w : warehouses) dist[w.id] = inf;
    if (!dist.contains(fromId) || !dist.contains(toId)) return false;

    using Node = std::pair<double, int>;
    std::priority_queue<Node, std::vector<Node>, std::greater<Node>> pq;
    dist[fromId] = 0.0;
    pq.push({0.0, fromId});

    while (!pq.empty()) {
        const auto [d, u] = pq.top();
        pq.pop();
        if (d != dist[u]) continue;
        if (u == toId) break;
        auto it = graph.find(u);
        if (it == graph.end()) continue;
        for (const auto& edge : it->second) {
            const double next = d + edge.distance;
            if (next < dist[edge.to]) {
                dist[edge.to] = next;
                prev[edge.to] = u;
                pq.push({next, edge.to});
            }
        }
    }
    return std::isfinite(dist[toId]);
}

} // namespace

// ---------------------------------------------------------------------------
// WarehouseOptimizer
// ---------------------------------------------------------------------------
double WarehouseOptimizer::routeMetric(int fromWarehouseId, int toWarehouseId,
                                         double* shippingCost, double* travelHours) const {
    if (fromWarehouseId == toWarehouseId) {
        if (shippingCost) *shippingCost = 0.0;
        if (travelHours) *travelHours = 0.0;
        return 0.0;
    }

    const auto warehouses = loadWarehouses(db_);
    if (warehouses.empty()) return std::numeric_limits<double>::infinity();
    const auto graph = loadRouteGraph(db_);

    std::unordered_map<int, double> dist;
    std::unordered_map<int, int> prev;
    if (!runDijkstra(graph, warehouses, fromWarehouseId, toWarehouseId, dist, prev)) {
        return std::numeric_limits<double>::infinity();
    }

    int node = toWarehouseId;
    double totalCost = 0.0;
    double totalHours = 0.0;
    while (node != fromWarehouseId) {
        auto pit = prev.find(node);
        if (pit == prev.end()) break;
        const int parent = pit->second;
        auto git = graph.find(parent);
        if (git != graph.end()) {
            for (const auto& edge : git->second) {
                if (edge.to == node) {
                    totalCost += edge.cost;
                    totalHours += edge.hours;
                    break;
                }
            }
        }
        node = parent;
    }

    if (shippingCost) *shippingCost = totalCost;
    if (travelHours) *travelHours = totalHours;
    return dist[toWarehouseId];
}

std::vector<Allocation> WarehouseOptimizer::allocate(int productId, int quantity,
                                                     const std::string& destinationCity) const {
    if (quantity <= 0) throw ValidationError("Fulfillment quantity must be positive.");

    const auto warehouses = loadWarehouses(db_);
    const std::string dest = lower(trim(destinationCity));
    int destWarehouseId = 0;
    std::optional<Geo> target = knownCity(destinationCity);

    for (const auto& w : warehouses) {
        if (lower(w.city) == dest) {
            destWarehouseId = w.id;
            target = Geo{w.latitude, w.longitude};
            break;
        }
    }

    bool usedFallback = false;
    if (!target) {
        // Unknown cities default to Pune coordinates for demo distance scoring.
        target = Geo{18.5204, 73.8567};
        usedFallback = true;
    }

    struct Candidate {
        Warehouse w;
        int stock;
        double distance;
        double cost;
        double hours;
        double score;
    };
    std::vector<Candidate> candidates;

    for (const auto& w : warehouses) {
        Statement st(db_.handle(),
                     "SELECT COALESCE(quantity - reserved_quantity, 0) FROM inventory "
                     "WHERE product_id = ? AND warehouse_id = ?;");
        st.bind(1, productId);
        st.bind(2, w.id);
        const int stock = st.step() ? st.integer(0) : 0;
        if (stock <= 0) continue;

        double distance = 0.0;
        double cost = 0.0;
        double hours = 0.0;
        if (destWarehouseId > 0) {
            distance = routeMetric(w.id, destWarehouseId, &cost, &hours);
        }
        if (destWarehouseId == 0 || !std::isfinite(distance)) {
            distance = haversineKm(Geo{w.latitude, w.longitude}, *target);
            cost = 80.0 + distance * 0.9;
            hours = distance / 45.0 + 1.0;
        }

        const double score = 0.45 * cost + 0.35 * hours * 40.0 + 0.20 * distance;
        candidates.push_back({w, stock, distance, cost, hours, score});
    }

    std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
        return a.score < b.score;
    });

    int remaining = quantity;
    std::vector<Allocation> out;
    for (const auto& c : candidates) {
        if (remaining <= 0) break;
        const int take = std::min(remaining, c.stock);
        out.push_back({c.w.id, c.w.city, take, c.distance, c.cost, c.hours, usedFallback});
        remaining -= take;
    }

    if (remaining > 0) {
        throw ValidationError("Insufficient stock across all warehouses for product #" +
                              std::to_string(productId) + " (short by " + std::to_string(remaining) + ").");
    }
    return out;
}

void WarehouseOptimizer::addRoute(const User& actor, int fromWarehouseId, int toWarehouseId,
                                  double distanceKm, double shippingCost, double travelHours,
                                  bool bidirectional) {
    requireAdmin(actor);
    if (fromWarehouseId == toWarehouseId) {
        throw ValidationError("Route source and destination warehouses must differ.");
    }
    if (!std::isfinite(distanceKm) || !std::isfinite(shippingCost) || !std::isfinite(travelHours) ||
        distanceKm < 0 || shippingCost < 0 || travelHours < 0) {
        throw ValidationError("Route distance, shipping cost, and travel hours must be finite and non-negative.");
    }

    for (int id : {fromWarehouseId, toWarehouseId}) {
        Statement w(db_.handle(), "SELECT COUNT(*) FROM warehouses WHERE warehouse_id = ?;");
        w.bind(1, id);
        if (!w.step() || w.integer(0) == 0) throw ValidationError("Route references an unknown warehouse.");
    }

    Transaction tx(db_);
    auto upsertEdge = [&](int fromId, int toId) {
        Statement s(db_.handle(),
                    "INSERT INTO warehouse_routes(from_warehouse_id, to_warehouse_id, distance_km, shipping_cost, travel_hours) "
                    "VALUES (?, ?, ?, ?, ?) "
                    "ON CONFLICT(from_warehouse_id, to_warehouse_id) DO UPDATE SET "
                    "distance_km = excluded.distance_km, shipping_cost = excluded.shipping_cost, "
                    "travel_hours = excluded.travel_hours;");
        s.bind(1, fromId);
        s.bind(2, toId);
        s.bind(3, distanceKm);
        s.bind(4, shippingCost);
        s.bind(5, travelHours);
        s.execute();
    };
    upsertEdge(fromWarehouseId, toWarehouseId);
    if (bidirectional) upsertEdge(toWarehouseId, fromWarehouseId);
    tx.commit();
}

std::vector<std::pair<std::string, double>> WarehouseOptimizer::shortestRoute(const std::string& fromCity,
                                                                              const std::string& toCity) const {
    const auto warehouses = loadWarehouses(db_);
    std::unordered_map<int, std::string> cityById;
    int fromId = 0;
    int toId = 0;
    const std::string fromLower = lower(trim(fromCity));
    const std::string toLower = lower(trim(toCity));

    for (const auto& w : warehouses) {
        cityById[w.id] = w.city;
        if (lower(w.city) == fromLower) fromId = w.id;
        if (lower(w.city) == toLower) toId = w.id;
    }
    if (fromId == 0 || toId == 0) {
        throw ValidationError("Dijkstra route lookup requires configured warehouse cities.");
    }
    if (fromId == toId) {
        return {{cityById[fromId], 0.0}};
    }

    const auto graph = loadRouteGraph(db_);
    std::unordered_map<int, double> dist;
    std::unordered_map<int, int> prev;
    if (!runDijkstra(graph, warehouses, fromId, toId, dist, prev)) {
        throw ValidationError("No route exists between those warehouses.");
    }

    std::vector<int> path;
    for (int cur = toId;; cur = prev.at(cur)) {
        path.push_back(cur);
        if (cur == fromId) break;
        if (!prev.contains(cur)) throw ValidationError("Route reconstruction failed.");
    }
    std::reverse(path.begin(), path.end());

    std::vector<std::pair<std::string, double>> out;
    out.reserve(path.size());
    for (int id : path) {
        out.emplace_back(cityById[id], dist[id]);
    }
    return out;
}

// ---------------------------------------------------------------------------
// IntelligenceEngine
// ---------------------------------------------------------------------------
double IntelligenceEngine::movingAverage(const std::vector<int>& sales) const {
    if (sales.empty()) return 0.0;
    const double total = std::accumulate(sales.begin(), sales.end(), 0.0);
    return total / static_cast<double>(sales.size());
}

double IntelligenceEngine::movingAverage(int productId, int days) const {
    return movingAverage(inventory_.salesByDay(productId, days));
}

double IntelligenceEngine::weightedMovingAverage(const std::vector<int>& sales) const {
    if (sales.empty()) return 0.0;
    double sum = 0.0;
    double weightTotal = 0.0;
    for (size_t i = 0; i < sales.size(); ++i) {
        const double weight = static_cast<double>(i + 1);
        sum += static_cast<double>(sales[i]) * weight;
        weightTotal += weight;
    }
    return weightTotal > 0.0 ? sum / weightTotal : 0.0;
}

double IntelligenceEngine::weightedMovingAverage(int productId, int days) const {
    return weightedMovingAverage(inventory_.salesByDay(productId, days));
}

double IntelligenceEngine::demandTrendPercent(const std::vector<int>& sales, int windowDays) const {
    windowDays = std::clamp(windowDays, 1, 90);
    const size_t needed = static_cast<size_t>(windowDays) * 2;
    if (sales.size() < needed) return 0.0;

    const size_t offset = sales.size() - needed;
    double previous = 0.0;
    double recent = 0.0;
    for (int i = 0; i < windowDays; ++i) {
        previous += static_cast<double>(sales[offset + static_cast<size_t>(i)]);
        recent += static_cast<double>(sales[offset + static_cast<size_t>(windowDays + i)]);
    }
    if (previous == 0.0) return recent > 0.0 ? 100.0 : 0.0;
    return ((recent - previous) / previous) * 100.0;
}

double IntelligenceEngine::demandTrendPercent(int productId, int windowDays) const {
    windowDays = std::clamp(windowDays, 1, 90);
    return demandTrendPercent(inventory_.salesByDay(productId, windowDays * 2), windowDays);
}

double IntelligenceEngine::calculateEOQ(double annualDemand, double orderingCost, double annualHoldingCost) const {
    if (annualDemand <= 0.0 || orderingCost <= 0.0 || annualHoldingCost <= 0.0) return 0.0;
    return std::sqrt((2.0 * annualDemand * orderingCost) / annualHoldingCost);
}

double IntelligenceEngine::calculateSafetyStock(const std::vector<int>& dailySales, int leadTimeDays,
                                                double serviceFactor) const {
    if (leadTimeDays < 0 || serviceFactor < 0.0) {
        throw ValidationError("Lead time and service factor cannot be negative.");
    }
    if (dailySales.empty() || leadTimeDays == 0 || serviceFactor == 0.0) return 0.0;

    const double mean = movingAverage(dailySales);
    double variance = 0.0;
    for (int value : dailySales) {
        const double delta = static_cast<double>(value) - mean;
        variance += delta * delta;
    }
    variance /= static_cast<double>(dailySales.size());
    return serviceFactor * std::sqrt(variance) * std::sqrt(static_cast<double>(leadTimeDays));
}

int IntelligenceEngine::calculateReorderPoint(double averageDailyDemand, int leadTimeDays, int safetyStock) const {
    if (averageDailyDemand < 0.0 || leadTimeDays < 0 || safetyStock < 0) {
        throw ValidationError("Demand, lead time, and safety stock cannot be negative.");
    }
    return static_cast<int>(std::ceil(averageDailyDemand * static_cast<double>(leadTimeDays))) + safetyStock;
}

std::vector<SupplierQuote> IntelligenceEngine::rankSuppliers(int productId) const {
    auto quotes = inventory_.supplierQuotes(productId);
    if (quotes.empty()) return quotes;

    double minPrice = quotes.front().unitPrice;
    double maxPrice = quotes.front().unitPrice;
    int minLead = quotes.front().leadTimeDays;
    int maxLead = quotes.front().leadTimeDays;
    for (const auto& q : quotes) {
        minPrice = std::min(minPrice, q.unitPrice);
        maxPrice = std::max(maxPrice, q.unitPrice);
        minLead = std::min(minLead, q.leadTimeDays);
        maxLead = std::max(maxLead, q.leadTimeDays);
    }

    for (auto& q : quotes) {
        const double priceScore = (maxPrice == minPrice)
                                      ? 100.0
                                      : 100.0 * (maxPrice - q.unitPrice) / (maxPrice - minPrice);
        const double leadScore = (maxLead == minLead)
                                     ? 100.0
                                     : 100.0 * static_cast<double>(maxLead - q.leadTimeDays) /
                                           static_cast<double>(maxLead - minLead);
        const double ratingScore = q.supplier.rating * 20.0;
        q.score = 0.30 * priceScore + 0.25 * leadScore + 0.20 * ratingScore + 0.25 * q.supplier.reliability;
    }

    std::sort(quotes.begin(), quotes.end(), [](const SupplierQuote& a, const SupplierQuote& b) {
        return a.score > b.score;
    });
    return quotes;
}

ProductAnalysis IntelligenceEngine::analyzeProduct(int productId) const {
    Statement p(db_.handle(), "SELECT name, price FROM products WHERE product_id = ? AND active = 1;");
    p.bind(1, productId);
    if (!p.step()) throw ValidationError("Product not found.");

    const std::string name = p.text(0);
    const double price = p.real(1);

    // Fetch 30 days of daily sales in a single grouped SQL query and derive all demand metrics in memory.
    const std::vector<int> sales30 = inventory_.salesByDay(productId, 30);
    const std::vector<int> sales7(sales30.end() - std::min<size_t>(7, sales30.size()), sales30.end());
    const std::vector<int> sales14(sales30.end() - std::min<size_t>(14, sales30.size()), sales30.end());

    const auto ranked = rankSuppliers(productId);
    const int leadTime = ranked.empty() ? inventory_.primarySupplierLeadTime(productId)
                                        : ranked.front().leadTimeDays;

    ProductAnalysis a;
    a.productId = productId;
    a.productName = name;
    a.currentStock = inventory_.availableStock(productId);
    a.physicalStock = inventory_.totalStock(productId);
    a.averageDailyDemand = movingAverage(sales30);
    a.weightedDailyDemand = weightedMovingAverage(sales7);
    a.trendPercent = demandTrendPercent(sales14, 7);
    a.leadTimeDays = leadTime;
    a.daysSinceLastSale = inventory_.daysSinceLastSale(productId);

    int configuredSafety = 0;
    {
        Statement s(db_.handle(), "SELECT COALESCE(MAX(safety_stock), 0) FROM inventory WHERE product_id = ?;");
        s.bind(1, productId);
        if (s.step()) configuredSafety = s.integer(0);
    }
    const int computedSafety = static_cast<int>(std::ceil(calculateSafetyStock(sales30, a.leadTimeDays, 1.65)));
    a.safetyStock = std::max(configuredSafety, computedSafety);
    if (a.safetyStock == 0 && a.averageDailyDemand > 0.0) {
        a.safetyStock = static_cast<int>(std::ceil(a.averageDailyDemand * 0.5));
    }

    const double ropDemand = (a.weightedDailyDemand > 0.0) ? a.weightedDailyDemand : a.averageDailyDemand;
    a.reorderPoint = calculateReorderPoint(ropDemand, a.leadTimeDays, a.safetyStock);

    // Example EOQ constants: Rs 100 per purchase order and 20% annual holding cost rate.
    const double annualDemand = a.averageDailyDemand * 365.0;
    a.eoq = calculateEOQ(annualDemand, 100.0, std::max(1.0, price * 0.20));
    a.recommendedQuantity = (a.currentStock < a.reorderPoint)
                                ? std::max(a.reorderPoint - a.currentStock, static_cast<int>(std::ceil(a.eoq)))
                                : 0;

    a.deadStock = (a.currentStock > 10 && a.daysSinceLastSale >= 30);

    const double demandBasis = std::max(a.weightedDailyDemand, a.averageDailyDemand);
    const double coverage = (demandBasis > 0.0) ? static_cast<double>(a.currentStock) / demandBasis : 9999.0;
    const double leadRisk = (a.leadTimeDays > 0 && coverage < static_cast<double>(a.leadTimeDays))
                                ? (1.0 - coverage / static_cast<double>(a.leadTimeDays)) * 60.0
                                : 0.0;
    const double stockRisk = (a.reorderPoint > 0)
                                 ? (1.0 - static_cast<double>(a.currentStock) / static_cast<double>(a.reorderPoint)) * 100.0
                                 : 0.0;

    a.riskScore = static_cast<int>(std::clamp(std::max(stockRisk, leadRisk) + (a.currentStock == 0 ? 30.0 : 0.0), 0.0, 100.0));
    if (a.riskScore >= 81) a.riskLevel = "CRITICAL";
    else if (a.riskScore >= 61) a.riskLevel = "HIGH";
    else if (a.riskScore >= 31) a.riskLevel = "MEDIUM";
    else a.riskLevel = "LOW";

    const int overstockLimit = std::max(a.reorderPoint * 3, static_cast<int>(a.averageDailyDemand * 60.0));
    const bool overstocked = (a.reorderPoint > 0 && a.currentStock > overstockLimit);

    int health = 100 - (a.riskScore / 2) - (a.deadStock ? 25 : 0) - (overstocked ? 10 : 0);
    a.healthScore = std::clamp(health, 0, 100);

    if (a.deadStock) {
        a.recommendation = "CLEARANCE";
        a.reason = "No recent sales for " + std::to_string(a.daysSinceLastSale) +
                   " days while available stock exceeds 10 units.";
    } else if (a.currentStock < a.reorderPoint) {
        a.recommendation = "REORDER";
        a.reason = "Available stock is below the calculated reorder point.";
    } else if (a.trendPercent > 25.0) {
        a.recommendation = "MONITOR";
        a.reason = "Demand increased by " + std::to_string(static_cast<int>(a.trendPercent)) +
                   "% over the recent 7-day window.";
    } else if (overstocked) {
        a.recommendation = "OVERSTOCK";
        a.reason = "Available stock is high relative to recent demand.";
    } else {
        a.recommendation = "NO_ACTION";
        a.reason = "Stock level is within the normal operating range.";
    }
    return a;
}

std::vector<ProductAnalysis> IntelligenceEngine::analyzeAll() const {
    Statement s(db_.handle(), "SELECT product_id FROM products WHERE active = 1 ORDER BY product_id;");
    std::vector<int> ids;
    while (s.step()) ids.push_back(s.integer(0));

    std::vector<ProductAnalysis> out;
    out.reserve(ids.size());
    for (int id : ids) out.push_back(analyzeProduct(id));
    return out;
}

std::vector<Recommendation> IntelligenceEngine::recommendations(const std::vector<ProductAnalysis>& analyses) const {
    std::vector<Recommendation> out;
    for (const auto& a : analyses) {
        if (a.recommendation == "NO_ACTION") continue;

        Recommendation rec;
        rec.productId = a.productId;
        rec.productName = a.productName;
        rec.type = a.recommendation;
        rec.riskLevel = a.riskLevel;
        rec.riskScore = a.riskScore;
        rec.reason = a.reason;

        if (a.recommendation == "REORDER") {
            rec.suggestedQuantity = a.recommendedQuantity;
            const auto quotes = rankSuppliers(a.productId);
            if (!quotes.empty()) {
                rec.preferredSupplierId = quotes.front().supplier.id;
                rec.preferredSupplierName = quotes.front().supplier.name;
                rec.suggestedQuantity = std::max(rec.suggestedQuantity, quotes.front().minimumOrderQuantity);
                rec.estimatedCost = quotes.front().unitPrice * static_cast<double>(rec.suggestedQuantity);
            }
        }
        out.push_back(std::move(rec));
    }

    std::sort(out.begin(), out.end(), [](const Recommendation& a, const Recommendation& b) {
        if (a.riskScore != b.riskScore) return a.riskScore > b.riskScore;
        return a.productName < b.productName;
    });
    return out;
}

std::vector<Recommendation> IntelligenceEngine::recommendations() const {
    return recommendations(analyzeAll());
}

int IntelligenceEngine::overallInventoryHealthScore(const std::vector<ProductAnalysis>& analyses) const {
    if (analyses.empty()) return 100;
    double sum = 0.0;
    for (const auto& a : analyses) sum += static_cast<double>(a.healthScore);
    return static_cast<int>(std::round(sum / static_cast<double>(analyses.size())));
}

int IntelligenceEngine::overallInventoryHealthScore() const {
    return overallInventoryHealthScore(analyzeAll());
}

void IntelligenceEngine::printAnalysis(const ProductAnalysis& a) const {
    std::cout << "\n================================================\n"
              << a.productName << " (ID " << a.productId << ")\n"
              << "================================================\n"
              << "Available stock         : " << a.currentStock
              << " (physical: " << a.physicalStock << ")\n"
              << std::fixed << std::setprecision(2)
              << "Average daily demand    : " << a.averageDailyDemand << "\n"
              << "Weighted daily demand   : " << a.weightedDailyDemand << "\n"
              << "Demand trend            : " << a.trendPercent << "%\n"
              << "Supplier lead time      : " << a.leadTimeDays << " days\n"
              << "Safety stock            : " << a.safetyStock << "\n"
              << "Reorder point           : " << a.reorderPoint << "\n"
              << "EOQ recommendation      : " << std::ceil(a.eoq) << " units\n"
              << "Suggested reorder       : " << a.recommendedQuantity << " units\n"
              << "Days since last sale    : " << a.daysSinceLastSale << "\n"
              << "Risk                    : " << a.riskLevel << " (" << a.riskScore << "/100)\n"
              << "Dead stock              : " << (a.deadStock ? "YES" : "NO") << "\n"
              << "Product health score    : " << a.healthScore << "/100\n"
              << "Recommendation          : " << a.recommendation << "\n"
              << "Reason                  : " << a.reason << "\n";

    std::cout << std::fixed << std::setprecision(1);
    for (const auto& r : rankSuppliers(a.productId)) {
        std::cout << "Supplier option         : " << r.supplier.name
                  << " | cost " << money(r.unitPrice)
                  << " | lead " << r.leadTimeDays << " days"
                  << " | rating " << r.supplier.rating
                  << " | reliability " << r.supplier.reliability
                  << " | score " << r.score << "\n";
    }
}

} // namespace smartstock

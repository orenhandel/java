package com.example.webapp;

import org.springframework.beans.factory.annotation.Autowired;
import org.springframework.web.bind.annotation.*;
import org.springframework.http.ResponseEntity;

import java.util.*;
import java.util.concurrent.ThreadLocalRandom;

@RestController
@RequestMapping("/api")
public class WebController {

    @Autowired
    private BackgroundProcessor backgroundProcessor;
    
    @Autowired
    private UserService userService;

    @GetMapping("/")
    public Map<String, Object> home() {
        backgroundProcessor.getRequestCounter().incrementAndGet();
        
        Map<String, Object> response = new HashMap<>();
        response.put("message", "Spring Web Application");
        response.put("timestamp", System.currentTimeMillis());
        response.put("version", "1.0.0");
        response.put("totalRequests", backgroundProcessor.getRequestCounter().get());
        
        return response;
    }

    @GetMapping("/health")
    public Map<String, Object> health() {
        backgroundProcessor.getRequestCounter().incrementAndGet();
        
        Runtime runtime = Runtime.getRuntime();
        Map<String, Object> health = new HashMap<>();
        health.put("status", "UP");
        health.put("memory", Map.of(
            "used", (runtime.totalMemory() - runtime.freeMemory()) / (1024 * 1024) + "MB",
            "free", runtime.freeMemory() / (1024 * 1024) + "MB",
            "total", runtime.totalMemory() / (1024 * 1024) + "MB",
            "max", runtime.maxMemory() / (1024 * 1024) + "MB"
        ));
        health.put("requests", backgroundProcessor.getRequestCounter().get());
        
        return health;
    }

    @GetMapping("/users")
    public List<User> getUsers() {
        backgroundProcessor.getRequestCounter().incrementAndGet();
        return userService.getAllUsers();
    }

    @PostMapping("/users")
    public User createUser(@RequestBody User user) {
        backgroundProcessor.getRequestCounter().incrementAndGet();
        return userService.saveUser(user);
    }

    @GetMapping("/users/{id}")
    public ResponseEntity<User> getUser(@PathVariable Long id) {
        backgroundProcessor.getRequestCounter().incrementAndGet();
        Optional<User> user = userService.findById(id);
        return user.map(ResponseEntity::ok).orElse(ResponseEntity.notFound().build());
    }

    @GetMapping("/simulate/work")
    public Map<String, Object> simulateWork() {
        backgroundProcessor.getRequestCounter().incrementAndGet();
        
        long start = System.currentTimeMillis();
        
        // Simulate some processing work
        List<String> data = new ArrayList<>();
        for (int i = 0; i < 1000; i++) {
            data.add("Item-" + ThreadLocalRandom.current().nextInt(10000));
        }
        
        // Sort the data
        Collections.sort(data);
        
        // Filter the data
        List<String> filtered = data.stream()
                .filter(s -> s.hashCode() % 3 == 0)
                .toList();
        
        long duration = System.currentTimeMillis() - start;
        
        Map<String, Object> result = new HashMap<>();
        result.put("processingTime", duration + "ms");
        result.put("itemsProcessed", data.size());
        result.put("itemsFiltered", filtered.size());
        result.put("timestamp", System.currentTimeMillis());
        
        return result;
    }

    @GetMapping("/simulate/database")
    public Map<String, Object> simulateDatabase() {
        backgroundProcessor.getRequestCounter().incrementAndGet();
        
        long start = System.currentTimeMillis();
        
        // Create some test users
        for (int i = 0; i < 10; i++) {
            User user = new User();
            user.setName("TestUser-" + ThreadLocalRandom.current().nextInt(1000));
            user.setEmail(user.getName().toLowerCase() + "@example.com");
            userService.saveUser(user);
        }
        
        // Query the users
        List<User> users = userService.getAllUsers();
        
        long duration = System.currentTimeMillis() - start;
        
        Map<String, Object> result = new HashMap<>();
        result.put("operationTime", duration + "ms");
        result.put("usersCreated", 10);
        result.put("totalUsers", users.size());
        result.put("timestamp", System.currentTimeMillis());
        
        return result;
    }
}
